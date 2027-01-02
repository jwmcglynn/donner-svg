#define IMGUI_DEFINE_MATH_OPERATORS
#include "donner/engine/editor/EditorPanels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "donner/editor/EditorTheme.h"
#include "donner/engine/editor/EngineDockLayout.h"

namespace donner::engine {

namespace {

constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
constexpr double kDegToRad = 3.14159265358979323846 / 180.0;

Vector3d QuaternionToEulerDegrees(const Quaterniond& q) {
  const double sinrCosp = 2.0 * (q.w * q.x + q.y * q.z);
  const double cosrCosp = 1.0 - 2.0 * (q.x * q.x + q.y * q.y);
  const double roll = std::atan2(sinrCosp, cosrCosp);

  const double sinp = std::clamp(2.0 * (q.w * q.y - q.z * q.x), -1.0, 1.0);
  const double pitch = std::asin(sinp);

  const double sinyCosp = 2.0 * (q.w * q.z + q.x * q.y);
  const double cosyCosp = 1.0 - 2.0 * (q.y * q.y + q.z * q.z);
  const double yaw = std::atan2(sinyCosp, cosyCosp);

  return {roll * kRadToDeg, pitch * kRadToDeg, yaw * kRadToDeg};
}

Quaterniond EulerDegreesToQuaternion(const Vector3d& deg) {
  const Quaterniond qx = Quaterniond::FromAxisAngle({1.0, 0.0, 0.0}, deg.x * kDegToRad);
  const Quaterniond qy = Quaterniond::FromAxisAngle({0.0, 1.0, 0.0}, deg.y * kDegToRad);
  const Quaterniond qz = Quaterniond::FromAxisAngle({0.0, 0.0, 1.0}, deg.z * kDegToRad);
  return (qz * qy * qx).normalized();
}

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  if (needle.size() > haystack.size()) {
    return false;
  }
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    bool ok = true;
    for (size_t j = 0; j < needle.size(); ++j) {
      const char a = haystack[i + j] >= 'A' && haystack[i + j] <= 'Z'
                         ? static_cast<char>(haystack[i + j] + 32)
                         : haystack[i + j];
      const char b =
          needle[j] >= 'A' && needle[j] <= 'Z' ? static_cast<char>(needle[j] + 32) : needle[j];
      if (a != b) {
        ok = false;
        break;
      }
    }
    if (ok) {
      return true;
    }
  }
  return false;
}

bool InputTextStdString(const char* label, std::string& str, ImGuiInputTextFlags flags = 0,
                        const char* hint = nullptr) {
  std::array<char, 512> buf{};
  const size_t copyLen = std::min(str.size(), buf.size() - 1u);
  std::memcpy(buf.data(), str.data(), copyLen);
  buf[copyLen] = '\0';
  const bool changed = hint != nullptr
                           ? ImGui::InputTextWithHint(label, hint, buf.data(), buf.size(), flags)
                           : ImGui::InputText(label, buf.data(), buf.size(), flags);
  if (changed) {
    str.assign(buf.data());
    return true;
  }
  return false;
}

ImU32 BadgeColorForAssetType(EditorAssetType type) {
  switch (type) {
    case EditorAssetType::Svg: return IM_COL32(49, 198, 179, 255);
    case EditorAssetType::Gltf: return IM_COL32(76, 141, 246, 255);
    case EditorAssetType::TileSet: return IM_COL32(154, 124, 247, 255);
    case EditorAssetType::Prefab: return IM_COL32(63, 185, 132, 255);
    case EditorAssetType::Scene: return IM_COL32(227, 179, 65, 255);
    case EditorAssetType::Audio: return IM_COL32(240, 122, 92, 255);
    case EditorAssetType::Rig: return IM_COL32(215, 118, 192, 255);
    case EditorAssetType::Particles: return IM_COL32(244, 162, 89, 255);
  }
  return IM_COL32(140, 148, 160, 255);
}

const char* ShortTagForAssetType(EditorAssetType type) {
  switch (type) {
    case EditorAssetType::Svg: return "SVG";
    case EditorAssetType::Gltf: return "3D";
    case EditorAssetType::TileSet: return "TILE";
    case EditorAssetType::Prefab: return "PREF";
    case EditorAssetType::Scene: return "SCN";
    case EditorAssetType::Audio: return "AUD";
    case EditorAssetType::Rig: return "RIG";
    case EditorAssetType::Particles: return "FX";
  }
  return "FILE";
}

bool MatchesHierarchySubtree(const EditorScene& scene, const EditorSceneEntity& entity,
                             std::string_view filter) {
  if (filter.empty() || ContainsCaseInsensitive(entity.name, filter)) {
    return true;
  }
  for (StableId childId : scene.childrenOf(entity.id)) {
    if (const EditorSceneEntity* child = scene.find(childId)) {
      if (MatchesHierarchySubtree(scene, *child, filter)) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

float ToolbarPanel::render(EditorModel& model, EditorToolMode activeTool,
                           EditorPlayModeState playState, const ToolbarCallbacks& callbacks,
                           float width) {
  const auto& theme = donner::editor::EditorTheme::Active();
  constexpr float kToolbarHeight = 42.0f;

  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(ImVec2(width, kToolbarHeight));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 7.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

  ImU32 bgColor = theme.surfaceRaised;
  if (playState == EditorPlayModeState::Playing) {
    bgColor = IM_COL32(36, 48, 42, 255);
  } else if (playState == EditorPlayModeState::Paused) {
    bgColor = IM_COL32(46, 42, 30, 255);
  }
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(bgColor));

  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking;
  if (ImGui::Begin(kEngineToolbarWindowName, nullptr, flags)) {
    const std::string saveLabel = model.isDirty() ? "Save*" : "Save";
    if (ImGui::Button(saveLabel.c_str())) {
      if (callbacks.onSave) {
        callbacks.onSave();
      } else if (!model.scenePath().empty()) {
        (void)model.saveScene();
      }
    }
    ImGui::SameLine();

    ImGui::BeginDisabled(!model.commands().canUndo());
    if (ImGui::Button("Undo")) {
      (void)model.undo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();

    ImGui::BeginDisabled(!model.commands().canRedo());
    if (ImGui::Button("Redo")) {
      (void)model.redo();
    }
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, 18.0f);

    const std::array<std::pair<EditorToolMode, const char*>, 5> tools = {{
        {EditorToolMode::Select, "Select"},
        {EditorToolMode::Move, "Move"},
        {EditorToolMode::Rotate, "Rotate"},
        {EditorToolMode::Scale, "Scale"},
        {EditorToolMode::TilePaint, "Tiles"},
    }};
    for (const auto& [mode, label] : tools) {
      const bool selected = activeTool == mode;
      if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(theme.accentDefault));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.accentInk));
      }
      if (ImGui::Button(label)) {
        if (callbacks.onToolChanged) {
          callbacks.onToolChanged(mode);
        }
      }
      if (selected) {
        ImGui::PopStyleColor(2);
      }
      ImGui::SameLine(0.0f, 4.0f);
    }

    const float centerStart = std::max(ImGui::GetCursorPosX() + 16.0f, width * 0.5f - 110.0f);
    ImGui::SameLine(centerStart);

    const bool isPlaying = playState == EditorPlayModeState::Playing;
    const bool isPaused = playState == EditorPlayModeState::Paused;
    const bool isActive = isPlaying || isPaused;

    if (isPlaying) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(theme.success));
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.accentInk));
    }
    if (ImGui::Button("Play")) {
      if (callbacks.onPlay) {
        callbacks.onPlay();
      }
    }
    if (isPlaying) {
      ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, 4.0f);

    if (isPaused) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(theme.warning));
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.accentInk));
    }
    ImGui::BeginDisabled(!isActive);
    if (ImGui::Button(isPaused ? "Resume" : "Pause")) {
      if (callbacks.onPause) {
        callbacks.onPause();
      }
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Step")) {
      if (callbacks.onStep) {
        callbacks.onStep();
      }
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Stop")) {
      if (callbacks.onStop) {
        callbacks.onStop();
      }
    }
    ImGui::EndDisabled();
    if (isPaused) {
      ImGui::PopStyleColor(2);
    }

    const char* modeText = isPlaying ? "PLAY MODE" : (isPaused ? "PAUSED" : "EDIT");
    const std::string statusText =
        model.scene().name + "  |  " + std::to_string(model.scene().entities.size()) +
        " entities  |  " + std::to_string(model.scene().tileGrid.cells.size()) + " tiles  |  " +
        modeText;
    const float textWidth = ImGui::CalcTextSize(statusText.c_str()).x;
    const float rightPos = width - textWidth - 16.0f;
    if (rightPos > ImGui::GetCursorPosX() + 12.0f) {
      ImGui::SameLine(rightPos);
      const ImU32 statusColor =
          isPlaying ? theme.success : (isPaused ? theme.warning : theme.textMuted);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(statusColor), "%s", statusText.c_str());
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(3);
  return kToolbarHeight;
}

EditorStatus HierarchyPanel::handleDropReparent(EditorModel& model, StableId childId,
                                                std::optional<StableId> newParentId) {
  return model.reparentEntity(childId, newParentId);
}

void HierarchyPanel::render(EditorModel& model, const HierarchyCallbacks& callbacks) {
  if (!ImGui::Begin(kEngineHierarchyWindowName)) {
    ImGui::End();
    return;
  }

  if (ImGui::Button("+ Entity")) {
    const std::optional<StableId> parent = model.primarySelection();
    (void)model.createEntity("Entity", parent);
  }
  ImGui::SameLine(0.0f, 4.0f);
  const std::optional<StableId> selected = model.primarySelection();
  ImGui::BeginDisabled(!selected.has_value());
  if (ImGui::Button("Dup") && selected.has_value()) {
    (void)model.duplicateEntity(*selected);
  }
  ImGui::SameLine(0.0f, 4.0f);
  if (ImGui::Button("Del") && selected.has_value()) {
    (void)model.deleteEntity(*selected);
  }
  ImGui::EndDisabled();

  ImGui::SetNextItemWidth(-1.0f);
  InputTextStdString("##HierarchySearch", searchFilter_, 0, "Filter entities...");
  ImGui::Separator();

  ImGui::BeginChild("##HierarchyTree", ImVec2(0.0f, -24.0f), false);
  const std::vector<StableId> roots = model.scene().childrenOf(std::nullopt);
  for (StableId rootId : roots) {
    if (const EditorSceneEntity* entity = model.scene().find(rootId)) {
      renderEntityNode(model, *entity, callbacks);
    }
  }
  ImGui::EndChild();

  ImGui::Separator();
  ImGui::Selectable("Drop here to move to scene root", false, ImGuiSelectableFlags_Disabled);
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntityDragPayloadType)) {
      if (payload->DataSize == sizeof(StableId)) {
        StableId draggedId{};
        std::memcpy(&draggedId, payload->Data, sizeof(StableId));
        (void)handleDropReparent(model, draggedId, std::nullopt);
      }
    }
    ImGui::EndDragDropTarget();
  }

  ImGui::End();
}

void HierarchyPanel::renderEntityNode(EditorModel& model, const EditorSceneEntity& entity,
                                      const HierarchyCallbacks& callbacks) {
  if (!MatchesHierarchySubtree(model.scene(), entity, searchFilter_)) {
    return;
  }

  const std::vector<StableId> children = model.scene().childrenOf(entity.id);
  const bool isSelected = model.isSelected(entity.id);

  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                             ImGuiTreeNodeFlags_DefaultOpen;
  if (children.empty()) {
    flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
  }
  if (isSelected) {
    flags |= ImGuiTreeNodeFlags_Selected;
  }

  ImGui::PushID(static_cast<int>(entity.id.value));
  std::string label =
      entity.name.empty() ? ("Entity #" + std::to_string(entity.id.value)) : entity.name;
  if (entity.prefab.has_value()) {
    label += " [P]";
  } else if (entity.components.count("SvgSprite") > 0) {
    label += " [SVG]";
  } else if (entity.components.count("MeshRenderer") > 0) {
    label += " [3D]";
  }

  const bool opened = ImGui::TreeNodeEx("##node", flags, "%s", label.c_str());

  if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
    if (ImGui::GetIO().KeyCtrl) {
      model.toggleSelection(entity.id);
    } else {
      model.selectOnly(entity.id);
    }
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    const auto svgIt = entity.components.find("SvgSprite");
    if (svgIt != entity.components.end()) {
      const auto pathIt = svgIt->second.find("asset");
      if (pathIt != svgIt->second.end() && pathIt->second.isString() &&
          !pathIt->second.asString()->empty() && callbacks.onOpenSvgAsset) {
        callbacks.onOpenSvgAsset(*pathIt->second.asString());
      }
    } else if (callbacks.onFocusEntity) {
      callbacks.onFocusEntity(entity.id);
    }
  }

  if (ImGui::BeginDragDropSource()) {
    const StableId payloadId = entity.id;
    ImGui::SetDragDropPayload(kEntityDragPayloadType, &payloadId, sizeof(StableId));
    ImGui::TextUnformatted(label.c_str());
    ImGui::EndDragDropSource();
  }

  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntityDragPayloadType)) {
      if (payload->DataSize == sizeof(StableId)) {
        StableId draggedId{};
        std::memcpy(&draggedId, payload->Data, sizeof(StableId));
        if (draggedId != entity.id) {
          (void)handleDropReparent(model, draggedId, entity.id);
        }
      }
    }
    ImGui::EndDragDropTarget();
  }

  if (ImGui::BeginPopupContextItem("entity_ctx")) {
    if (ImGui::MenuItem("Create Child")) {
      (void)model.createEntity("Child", entity.id);
    }
    if (ImGui::MenuItem("Duplicate")) {
      (void)model.duplicateEntity(entity.id);
    }
    if (ImGui::MenuItem("Rename")) {
      renamingEntity_ = entity.id;
      renameBuffer_ = entity.name;
    }
    if (ImGui::MenuItem("Delete")) {
      (void)model.deleteEntity(entity.id);
    }
    ImGui::EndPopup();
  }

  if (renamingEntity_ == entity.id) {
    ImGui::SetNextItemWidth(-1.0f);
    if (InputTextStdString("##rename", renameBuffer_, ImGuiInputTextFlags_EnterReturnsTrue)) {
      (void)model.renameEntity(entity.id, renameBuffer_);
      renamingEntity_.reset();
    }
  }

  if (opened && !children.empty()) {
    for (StableId childId : children) {
      if (const EditorSceneEntity* child = model.scene().find(childId)) {
        renderEntityNode(model, *child, callbacks);
      }
    }
    ImGui::TreePop();
  }

  ImGui::PopID();
}

std::string InspectorPanel::FormatFieldLabel(const ComponentFieldDesc& field) {
  std::string out = field.label.empty() ? field.name : field.label;
  if (!field.unit.empty()) {
    out += " (" + field.unit + ")";
  }
  return out;
}

EditorStatus InspectorPanel::ApplyFieldEdit(EditorModel& model, StableId entityId,
                                            std::string_view componentName,
                                            const ComponentFieldDesc& field,
                                            json::JsonValue newValue) {
  if (field.hasRange) {
    if (field.kind == ComponentFieldKind::Float && newValue.toDouble().has_value()) {
      const double clamped = std::clamp(*newValue.toDouble(), field.minValue, field.maxValue);
      newValue = json::JsonValue(clamped);
    } else if (field.kind == ComponentFieldKind::Int && newValue.toInt64().has_value()) {
      const int64_t clamped = std::clamp(*newValue.toInt64(), static_cast<int64_t>(field.minValue),
                                         static_cast<int64_t>(field.maxValue));
      newValue = json::JsonValue(clamped);
    }
  }
  return model.setComponentValue(entityId, std::string(componentName), field.name,
                                 std::move(newValue));
}

void InspectorPanel::render(EditorModel& model, const InspectorPlayBridge& playBridge) {
  if (!ImGui::Begin(kEngineInspectorWindowName)) {
    ImGui::End();
    return;
  }

  const std::optional<StableId> selectedId = model.primarySelection();
  if (!selectedId.has_value()) {
    const auto& theme = donner::editor::EditorTheme::Active();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.textMuted),
                       "Select an entity in Hierarchy or Scene to inspect.");
    ImGui::End();
    return;
  }

  const EditorSceneEntity* authored = model.scene().find(*selectedId);
  if (authored == nullptr) {
    ImGui::End();
    return;
  }
  const EditorSceneEntity& entity =
      (playBridge.active && playBridge.liveEntity != nullptr) ? *playBridge.liveEntity : *authored;

  if (playBridge.active) {
    const auto& theme = donner::editor::EditorTheme::Active();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.warning),
                       "Live Play Mode (use Keep to save back)");
    ImGui::Separator();
  }

  std::string nameEdit = entity.name;
  ImGui::SetNextItemWidth(-70.0f);
  if (InputTextStdString("##EntityName", nameEdit, ImGuiInputTextFlags_EnterReturnsTrue)) {
    if (!playBridge.active && nameEdit != entity.name) {
      (void)model.renameEntity(entity.id, nameEdit);
    }
  }
  ImGui::SameLine();
  const std::string idBadge = "#" + std::to_string(entity.id.value);
  ImGui::TextDisabled("%s", idBadge.c_str());

  if (entity.prefab.has_value()) {
    renderPrefabHeader(model, entity);
  }

  ImGui::Separator();
  renderTransform3DSection(model, entity, playBridge);

  const std::vector<std::string> compNames = [&]() {
    std::vector<std::string> keys;
    keys.reserve(entity.components.size());
    for (const auto& [k, v] : entity.components) {
      (void)v;
      keys.push_back(k);
    }
    return keys;
  }();

  for (const std::string& compName : compNames) {
    const auto it = entity.components.find(compName);
    if (it == entity.components.end()) {
      continue;
    }
    const ComponentDesc* desc = model.components().find(compName);
    renderComponentSection(model, entity, compName, it->second, desc, playBridge);
  }

  ImGui::Spacing();
  if (!playBridge.active) {
    if (ImGui::Button("+ Add Component", ImVec2(-1.0f, 0.0f))) {
      ImGui::OpenPopup("AddComponentPopup");
    }
    if (ImGui::BeginPopup("AddComponentPopup")) {
      for (const ComponentDesc& desc : model.components().all()) {
        const bool alreadyHas = entity.components.count(desc.typeName) > 0;
        ImGui::BeginDisabled(alreadyHas);
        const std::string itemLabel = desc.displayName + " (" + desc.category + ")";
        if (ImGui::MenuItem(itemLabel.c_str())) {
          const EditorPropertyMap defaults = desc.makeDefaultProperties();
          std::vector<std::unique_ptr<IEditorCommand>> batch;
          for (const auto& [k, v] : defaults) {
            batch.push_back(
                std::make_unique<SetComponentValueCommand>(entity.id, desc.typeName, k, v));
          }
          if (!batch.empty()) {
            (void)model.executeCommand(std::make_unique<CompositeEditorCommand>(
                "Add " + desc.displayName, std::move(batch)));
          }
        }
        ImGui::EndDisabled();
      }
      ImGui::EndPopup();
    }
  }

  ImGui::End();
}

void InspectorPanel::renderPrefabHeader(EditorModel& model, const EditorSceneEntity& entity) {
  const auto& theme = donner::editor::EditorTheme::Active();
  const EditorPrefabRef& prefab = *entity.prefab;
  ImGui::Spacing();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.accentDefault), "Prefab: %s",
                     prefab.source.c_str());
  ImGui::TextDisabled("%zu override(s)", prefab.overrides.size());
  ImGui::SameLine();
  ImGui::BeginDisabled(prefab.overrides.empty());
  if (ImGui::SmallButton("Apply")) {
    (void)model.applyPrefabOverrides(entity.id);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Revert All")) {
    (void)model.revertPrefabOverride(entity.id);
  }
  ImGui::EndDisabled();
}

void InspectorPanel::renderTransform3DSection(EditorModel& model, const EditorSceneEntity& entity,
                                              const InspectorPlayBridge& playBridge) {
  if (!ImGui::CollapsingHeader("Transform 3D", ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  Transform3D t = entity.transform3d.value_or(Transform3D{});

  float pos[3] = {static_cast<float>(t.position.x), static_cast<float>(t.position.y),
                  static_cast<float>(t.position.z)};
  const Vector3d euler = QuaternionToEulerDegrees(t.rotation);
  float rot[3] = {static_cast<float>(euler.x), static_cast<float>(euler.y),
                  static_cast<float>(euler.z)};
  float scl[3] = {static_cast<float>(t.scale.x), static_cast<float>(t.scale.y),
                  static_cast<float>(t.scale.z)};

  const float fieldItemWidth = std::max(110.0f, ImGui::GetContentRegionAvail().x * 0.54f);
  ImGui::PushItemWidth(fieldItemWidth);

  bool changed = false;
  if (ImGui::DragFloat3("Position (m)", pos, 0.05f)) {
    t.position = {pos[0], pos[1], pos[2]};
    changed = true;
  }
  if (ImGui::DragFloat3("Rotation (deg)", rot, 1.0f)) {
    t.rotation = EulerDegreesToQuaternion({rot[0], rot[1], rot[2]});
    changed = true;
  }
  if (ImGui::DragFloat3("Scale", scl, 0.05f)) {
    t.scale = {scl[0], scl[1], scl[2]};
    changed = true;
  }
  ImGui::PopItemWidth();

  if (changed && !playBridge.active) {
    (void)model.setTransform3D(entity.id, t);
  }
  if (playBridge.active && playBridge.onKeepTransform3D) {
    if (ImGui::SmallButton("Keep Transform")) {
      playBridge.onKeepTransform3D(entity.id);
    }
  }
}

void InspectorPanel::renderComponentSection(EditorModel& model, const EditorSceneEntity& entity,
                                            const std::string& compName,
                                            const EditorPropertyMap& props,
                                            const ComponentDesc* desc,
                                            const InspectorPlayBridge& playBridge) {
  ImGui::PushID(compName.c_str());
  const std::string header = desc != nullptr ? desc->displayName : compName;
  const bool open = ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
  if (open) {
    if (desc != nullptr) {
      for (const ComponentFieldDesc& field : desc->fields) {
        const auto propIt = props.find(field.name);
        const json::JsonValue& val = propIt != props.end() ? propIt->second : field.defaultValue;
        renderFieldWidget(model, entity.id, compName, field, val, playBridge);
      }
    } else {
      for (const auto& [key, val] : props) {
        ImGui::Text("%s: (%s)", key.c_str(), val.isString() ? val.asString()->c_str() : "value");
      }
    }
    if (!playBridge.active) {
      if (ImGui::SmallButton("Remove Component")) {
        (void)model.removeComponent(entity.id, compName);
      }
    }
  }
  ImGui::PopID();
}

void InspectorPanel::renderFieldWidget(EditorModel& model, StableId entityId,
                                       const std::string& compName, const ComponentFieldDesc& field,
                                       const json::JsonValue& currentVal,
                                       const InspectorPlayBridge& playBridge) {
  ImGui::PushID(field.name.c_str());
  const std::string label = FormatFieldLabel(field);
  const float widgetW =
      std::max(100.0f, ImGui::GetContentRegionAvail().x * (playBridge.active ? 0.44f : 0.54f));
  ImGui::PushItemWidth(widgetW);

  switch (field.kind) {
    case ComponentFieldKind::Bool: {
      bool v = currentVal.isBool() ? *currentVal.asBool() : false;
      if (ImGui::Checkbox(label.c_str(), &v) && !playBridge.active) {
        (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(v));
      }
      break;
    }
    case ComponentFieldKind::Int: {
      int v = currentVal.toInt64().has_value() ? static_cast<int>(*currentVal.toInt64()) : 0;
      const bool edited =
          field.hasRange
              ? ImGui::SliderInt(label.c_str(), &v, static_cast<int>(field.minValue),
                                 static_cast<int>(field.maxValue))
              : ImGui::DragInt(label.c_str(), &v, static_cast<float>(std::max(1.0, field.step)));
      if (edited && !playBridge.active) {
        (void)ApplyFieldEdit(model, entityId, compName, field,
                             json::JsonValue(static_cast<int64_t>(v)));
      }
      break;
    }
    case ComponentFieldKind::Float: {
      float v =
          currentVal.toDouble().has_value() ? static_cast<float>(*currentVal.toDouble()) : 0.0f;
      const bool edited =
          field.hasRange ? ImGui::SliderFloat(label.c_str(), &v, static_cast<float>(field.minValue),
                                              static_cast<float>(field.maxValue))
                         : ImGui::DragFloat(label.c_str(), &v, static_cast<float>(field.step));
      if (edited && !playBridge.active) {
        (void)ApplyFieldEdit(model, entityId, compName, field,
                             json::JsonValue(static_cast<double>(v)));
      }
      break;
    }
    case ComponentFieldKind::Vec2: {
      float v[2] = {0.0f, 0.0f};
      if (currentVal.isArray() && currentVal.asArray()->size() == 2u) {
        v[0] = static_cast<float>((*currentVal.asArray())[0].toDouble().value_or(0.0));
        v[1] = static_cast<float>((*currentVal.asArray())[1].toDouble().value_or(0.0));
      }
      if (ImGui::DragFloat2(label.c_str(), v, static_cast<float>(field.step)) &&
          !playBridge.active) {
        json::JsonValue::Array arr{json::JsonValue(static_cast<double>(v[0])),
                                   json::JsonValue(static_cast<double>(v[1]))};
        (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(std::move(arr)));
      }
      break;
    }
    case ComponentFieldKind::Vec3: {
      float v[3] = {0.0f, 0.0f, 0.0f};
      if (currentVal.isArray() && currentVal.asArray()->size() == 3u) {
        for (size_t i = 0; i < 3u; ++i) {
          v[i] = static_cast<float>((*currentVal.asArray())[i].toDouble().value_or(0.0));
        }
      }
      if (ImGui::DragFloat3(label.c_str(), v, static_cast<float>(field.step)) &&
          !playBridge.active) {
        json::JsonValue::Array arr{json::JsonValue(static_cast<double>(v[0])),
                                   json::JsonValue(static_cast<double>(v[1])),
                                   json::JsonValue(static_cast<double>(v[2]))};
        (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(std::move(arr)));
      }
      break;
    }
    case ComponentFieldKind::Color4: {
      float c[4] = {1.0f, 1.0f, 1.0f, 1.0f};
      if (currentVal.isArray() && currentVal.asArray()->size() == 4u) {
        for (size_t i = 0; i < 4u; ++i) {
          c[i] = static_cast<float>((*currentVal.asArray())[i].toDouble().value_or(1.0));
        }
      }
      if (ImGui::ColorEdit4(label.c_str(), c) && !playBridge.active) {
        json::JsonValue::Array arr{
            json::JsonValue(static_cast<double>(c[0])), json::JsonValue(static_cast<double>(c[1])),
            json::JsonValue(static_cast<double>(c[2])), json::JsonValue(static_cast<double>(c[3]))};
        (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(std::move(arr)));
      }
      break;
    }
    case ComponentFieldKind::Enum: {
      const std::string cur = currentVal.isString() ? *currentVal.asString() : std::string();
      if (ImGui::BeginCombo(label.c_str(), cur.c_str())) {
        for (const std::string& opt : field.enumOptions) {
          const bool selected = opt == cur;
          if (ImGui::Selectable(opt.c_str(), selected) && !playBridge.active) {
            (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(opt));
          }
        }
        ImGui::EndCombo();
      }
      break;
    }
    case ComponentFieldKind::String:
    case ComponentFieldKind::AssetRef: {
      std::string s = currentVal.isString() ? *currentVal.asString() : std::string();
      if (InputTextStdString(label.c_str(), s, ImGuiInputTextFlags_EnterReturnsTrue) &&
          !playBridge.active) {
        (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(s));
      }
      if (field.kind == ComponentFieldKind::AssetRef && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kAssetDragPayloadType)) {
          if (payload->Data != nullptr && payload->DataSize > 0 && !playBridge.active) {
            std::string dropped(static_cast<const char*>(payload->Data),
                                static_cast<size_t>(payload->DataSize));
            while (!dropped.empty() && dropped.back() == '\0') {
              dropped.pop_back();
            }
            (void)ApplyFieldEdit(model, entityId, compName, field, json::JsonValue(dropped));
          }
        }
        ImGui::EndDragDropTarget();
      }
      break;
    }
  }

  ImGui::PopItemWidth();
  if (playBridge.active && playBridge.onKeepComponentProperty) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Keep")) {
      playBridge.onKeepComponentProperty(entityId, compName, field.name);
    }
  }
  ImGui::PopID();
}

std::vector<EditorResult<EditorAssetRecord>> AssetsPanel::handleExternalFileDrop(
    EditorModel& model, const std::vector<std::filesystem::path>& externalFiles) {
  std::vector<EditorResult<EditorAssetRecord>> results;
  if (model.project() == nullptr) {
    for (size_t i = 0; i < externalFiles.size(); ++i) {
      results.push_back(Unexpected(
          EditorError{EditorErrorCode::InvalidState, "No open project for asset import"}));
    }
    return results;
  }
  for (const std::filesystem::path& path : externalFiles) {
    auto res = model.project()->importExternalFile(path, selectedFolder_);
    if (res.has_value()) {
      model.logInfo("Assets", "Imported " + res->relativePath);
    } else {
      model.logError("Assets", "Import failed: " + res.error().message);
    }
    results.push_back(std::move(res));
  }
  return results;
}

void AssetsPanel::render(EditorModel& model, const AssetsPanelCallbacks& callbacks) {
  if (!ImGui::Begin(kEngineAssetsWindowName)) {
    ImGui::End();
    return;
  }
  const auto& theme = donner::editor::EditorTheme::Active();
  if (model.project() == nullptr) {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.textMuted),
                       "Open a project folder to browse and import assets.");
    ImGui::End();
    return;
  }

  if (ImGui::Button("Import...")) {
    showImportPopup_ = true;
    ImGui::OpenPopup("ImportAssetModal");
  }
  ImGui::SameLine();
  if (ImGui::Button("Refresh")) {
    (void)model.project()->refresh();
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(180.0f);
  InputTextStdString("##AssetSearch", searchQuery_, 0, "Search assets...");
  ImGui::SameLine();

  const std::array<std::pair<std::optional<EditorAssetType>, const char*>, 5> filterButtons = {{
      {std::nullopt, "All"},
      {EditorAssetType::Svg, "SVG"},
      {EditorAssetType::Gltf, "glTF"},
      {EditorAssetType::TileSet, "Tiles"},
      {EditorAssetType::Prefab, "Prefabs"},
  }};
  for (const auto& [optType, label] : filterButtons) {
    const bool active = typeFilter_ == optType;
    if (active) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(theme.accentDefault));
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.accentInk));
    }
    if (ImGui::SmallButton(label)) {
      typeFilter_ = optType;
    }
    if (active) {
      ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, 4.0f);
  }
  ImGui::NewLine();

  if (ImGui::BeginPopupModal("ImportAssetModal", &showImportPopup_,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("External file path to import into current folder:");
    ImGui::SetNextItemWidth(340.0f);
    InputTextStdString("##ImportPath", importPathBuffer_);
    if (ImGui::Button("Import File")) {
      if (!importPathBuffer_.empty()) {
        (void)handleExternalFileDrop(model, {std::filesystem::path(importPathBuffer_)});
        importPathBuffer_.clear();
      }
      showImportPopup_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      showImportPopup_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  ImGui::Separator();

  const float folderPaneWidth = 148.0f;
  ImGui::BeginChild("##AssetFolders", ImVec2(folderPaneWidth, 0.0f), true);
  const std::vector<std::string> dirs = model.project()->folders();
  for (const std::string& dir : dirs) {
    const std::string display = dir.empty() ? "Project Root" : dir;
    if (ImGui::Selectable(display.c_str(), selectedFolder_ == dir)) {
      selectedFolder_ = dir;
    }
  }
  ImGui::EndChild();

  ImGui::SameLine();

  ImGui::BeginChild("##AssetGrid", ImVec2(0.0f, 0.0f), false);
  const std::vector<EditorAssetRecord> assets =
      model.project()->queryAssets(selectedFolder_, searchQuery_, typeFilter_);
  const float availWidth = std::max(120.0f, ImGui::GetContentRegionAvail().x);
  constexpr float kCardWidth = 104.0f;
  constexpr float kCardHeight = 96.0f;
  const int columns = std::max(1, static_cast<int>(availWidth / (kCardWidth + 10.0f)));

  int col = 0;
  for (const EditorAssetRecord& asset : assets) {
    ImGui::PushID(asset.relativePath.c_str());
    if (col > 0) {
      ImGui::SameLine(0.0f, 10.0f);
    }

    const bool isSelected = selectedAssetPath_ == asset.relativePath;
    ImGui::BeginGroup();
    const ImVec2 cardMin = ImGui::GetCursorScreenPos();
    const ImVec2 cardMax = ImVec2(cardMin.x + kCardWidth, cardMin.y + kCardHeight);
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    ImGui::InvisibleButton("##card", ImVec2(kCardWidth, kCardHeight));
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
      selectedAssetPath_ = asset.relativePath;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      if (callbacks.onOpenAsset) {
        callbacks.onOpenAsset(asset);
      }
    }

    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
      ImGui::SetDragDropPayload(kAssetDragPayloadType, asset.relativePath.c_str(),
                                asset.relativePath.size() + 1u);
      ImGui::Text("Place %s", asset.relativePath.c_str());
      ImGui::EndDragDropSource();
    }

    const ImU32 cardBg =
        isSelected ? theme.surfaceActive : (hovered ? theme.surfaceHover : theme.surfaceRaised);
    const ImU32 border = isSelected ? theme.accentDefault : theme.borderSubtle;
    drawList->AddRectFilled(cardMin, cardMax, cardBg, theme.radiusContainer);
    drawList->AddRect(cardMin, cardMax, border, theme.radiusContainer, 0, isSelected ? 1.5f : 1.0f);

    const ImVec2 thumbMin(cardMin.x + 12.0f, cardMin.y + 8.0f);
    const ImVec2 thumbMax(cardMax.x - 12.0f, cardMin.y + 62.0f);
    AssetThumbnailInfo thumb;
    if (callbacks.getThumbnail) {
      thumb = callbacks.getThumbnail(asset.relativePath);
    }
    if (thumb.textureId != 0) {
      drawList->AddRectFilled(thumbMin, thumbMax, theme.surfaceSunken, theme.radiusControl);
      drawList->AddImage(thumb.textureId, thumbMin, thumbMax);
    } else {
      const ImU32 badgeCol = BadgeColorForAssetType(asset.type);
      drawList->AddRectFilled(thumbMin, thumbMax, donner::editor::WithAlpha(badgeCol, 42),
                              theme.radiusControl);
      drawList->AddRect(thumbMin, thumbMax, donner::editor::WithAlpha(badgeCol, 180),
                        theme.radiusControl);
      const char* tag = ShortTagForAssetType(asset.type);
      const ImVec2 tagSize = ImGui::CalcTextSize(tag);
      const ImVec2 tagPos((thumbMin.x + thumbMax.x - tagSize.x) * 0.5f,
                          (thumbMin.y + thumbMax.y - tagSize.y) * 0.5f);
      drawList->AddText(tagPos, badgeCol, tag);
    }

    const std::string filename = std::filesystem::path(asset.relativePath).filename().string();
    std::string shortName = filename.size() > 13u ? (filename.substr(0, 11) + "..") : filename;
    const ImVec2 nameSize = ImGui::CalcTextSize(shortName.c_str());
    drawList->AddText(
        ImVec2(cardMin.x + std::max(6.0f, (kCardWidth - nameSize.x) * 0.5f), cardMin.y + 70.0f),
        theme.textPrimary, shortName.c_str());

    if (ImGui::BeginPopupContextItem("asset_ctx")) {
      if (ImGui::MenuItem("Instantiate in Scene")) {
        if (callbacks.onInstantiateAsset) {
          callbacks.onInstantiateAsset(asset);
        } else {
          (void)model.instantiateAsset(asset.relativePath);
        }
      }
      if (asset.type == EditorAssetType::Svg && ImGui::MenuItem("Open in SVG Editor")) {
        if (callbacks.onOpenAsset) {
          callbacks.onOpenAsset(asset);
        }
      }
      ImGui::EndPopup();
    }

    ImGui::EndGroup();
    ImGui::PopID();

    col = (col + 1) % columns;
  }

  ImGui::EndChild();
  ImGui::End();
}

void ConsolePanel::render(EditorModel& model) {
  if (!ImGui::Begin(kEngineConsoleWindowName)) {
    ImGui::End();
    return;
  }
  const auto& theme = donner::editor::EditorTheme::Active();

  size_t infoCount = 0;
  size_t warnCount = 0;
  size_t errCount = 0;
  for (const ConsoleEntry& entry : model.consoleEntries()) {
    if (entry.severity == ConsoleSeverity::Info) {
      ++infoCount;
    }
    if (entry.severity == ConsoleSeverity::Warning) {
      ++warnCount;
    }
    if (entry.severity == ConsoleSeverity::Error) {
      ++errCount;
    }
  }

  if (ImGui::SmallButton("Clear")) {
    model.clearConsole();
  }
  ImGui::SameLine();
  ImGui::Checkbox(("Info (" + std::to_string(infoCount) + ")").c_str(), &showInfo);
  ImGui::SameLine();
  ImGui::Checkbox(("Warn (" + std::to_string(warnCount) + ")").c_str(), &showWarnings);
  ImGui::SameLine();
  ImGui::Checkbox(("Err (" + std::to_string(errCount) + ")").c_str(), &showErrors);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1.0f);
  InputTextStdString("##ConsoleSearch", searchFilter, 0, "Filter logs...");
  ImGui::Separator();

  ImGui::BeginChild("##ConsoleScroll", ImVec2(0.0f, 0.0f), false);
  for (const ConsoleEntry& entry : model.consoleEntries()) {
    if (entry.severity == ConsoleSeverity::Info && !showInfo) {
      continue;
    }
    if (entry.severity == ConsoleSeverity::Warning && !showWarnings) {
      continue;
    }
    if (entry.severity == ConsoleSeverity::Error && !showErrors) {
      continue;
    }
    if (!searchFilter.empty() && !ContainsCaseInsensitive(entry.message, searchFilter) &&
        !ContainsCaseInsensitive(entry.category, searchFilter)) {
      continue;
    }

    ImU32 color = theme.textPrimary;
    const char* tag = "INFO";
    if (entry.severity == ConsoleSeverity::Warning) {
      color = theme.warning;
      tag = "WARN";
    } else if (entry.severity == ConsoleSeverity::Error) {
      color = theme.destructive;
      tag = "ERR ";
    }
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color), "[%s] [%s] %s", tag,
                       entry.category.c_str(), entry.message.c_str());
  }
  ImGui::EndChild();
  ImGui::End();
}

void RenderPlayModeFrameAccent(EditorPlayModeState playState, ImVec2 displaySize) {
  if (playState == EditorPlayModeState::Editing) {
    return;
  }
  const auto& theme = donner::editor::EditorTheme::Active();
  const ImU32 accent = playState == EditorPlayModeState::Playing ? theme.success : theme.warning;
  ImDrawList* fg = ImGui::GetForegroundDrawList();
  fg->AddRect(ImVec2(1.5f, 1.5f), ImVec2(displaySize.x - 1.5f, displaySize.y - 1.5f), accent, 0.0f,
              0, 4.0f);
}

}  // namespace donner::engine
