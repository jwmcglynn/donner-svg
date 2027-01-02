#define IMGUI_DEFINE_MATH_OPERATORS
#include "donner/engine/editor/TilePainter.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "donner/editor/EditorTheme.h"
#include "donner/engine/editor/EngineDockLayout.h"

namespace donner::engine {

namespace {

TileCollisionShape EffectiveCollisionShape(const TileCell& cell, const TileSetAsset& tileSet) {
  const TilePaletteEntry* def = tileSet.find(cell.tileId);
  if (def == nullptr) {
    return TileCollisionShape::SolidBox;
  }
  TileCollisionShape shape = def->collision;
  if ((cell.rotationSteps & 2u) != 0u) {
    if (shape == TileCollisionShape::RampUpRight) {
      return TileCollisionShape::RampUpLeft;
    }
    if (shape == TileCollisionShape::RampUpLeft) {
      return TileCollisionShape::RampUpRight;
    }
  }
  return shape;
}

bool IsSolidAt(const TileGrid& grid, const TileSetAsset& tileSet, int32_t x, int32_t y, int32_t z) {
  const auto it = grid.cells.find(TileCoord{x, y, z});
  if (it == grid.cells.end()) {
    return false;
  }
  return EffectiveCollisionShape(it->second, tileSet) == TileCollisionShape::SolidBox;
}

}  // namespace

TileSetAsset MakeDefaultTileSet() {
  TileSetAsset set;
  set.name = "Default Stage Tiles";
  set.cellSize = 1.0;
  set.tiles = {
      TilePaletteEntry{
          .id = "ground",
          .label = "Ground Block",
          .builtinMesh = "cube",
          .color = {0.42f, 0.56f, 0.68f, 1.0f},
          .collision = TileCollisionShape::SolidBox,
          .height = 1.0,
      },
      TilePaletteEntry{
          .id = "stone",
          .label = "Stone Wall",
          .builtinMesh = "cube",
          .color = {0.55f, 0.58f, 0.64f, 1.0f},
          .collision = TileCollisionShape::SolidBox,
          .height = 1.0,
      },
      TilePaletteEntry{
          .id = "ramp_right",
          .label = "Ramp Up-Right",
          .builtinMesh = "ramp",
          .color = {0.48f, 0.66f, 0.72f, 1.0f},
          .collision = TileCollisionShape::RampUpRight,
          .height = 1.0,
      },
      TilePaletteEntry{
          .id = "ramp_left",
          .label = "Ramp Up-Left",
          .builtinMesh = "ramp",
          .color = {0.48f, 0.66f, 0.72f, 1.0f},
          .collision = TileCollisionShape::RampUpLeft,
          .height = 1.0,
      },
      TilePaletteEntry{
          .id = "slab",
          .label = "Platform Slab",
          .builtinMesh = "slab",
          .color = {0.68f, 0.64f, 0.52f, 1.0f},
          .collision = TileCollisionShape::PlatformTop,
          .height = 0.5,
      },
      TilePaletteEntry{
          .id = "backdrop",
          .label = "Backdrop Block",
          .builtinMesh = "cube",
          .color = {0.34f, 0.39f, 0.48f, 1.0f},
          .collision = TileCollisionShape::None,
          .height = 1.0,
      },
  };
  return set;
}

std::vector<CollisionSegment2d> ComputePlayPlaneCollisionOutline(const TileGrid& grid,
                                                                 const TileSetAsset& tileSet) {
  std::vector<CollisionSegment2d> segments;
  const double cs = std::max(0.01, grid.cellSize);
  const int32_t pz = grid.playPlaneZ;

  for (const auto& [coord, cell] : grid.cells) {
    if (coord.z != pz) {
      continue;
    }
    const TileCollisionShape shape = EffectiveCollisionShape(cell, tileSet);
    if (shape == TileCollisionShape::None) {
      continue;
    }

    const double x0 = (static_cast<double>(coord.x) - 0.5) * cs;
    const double x1 = (static_cast<double>(coord.x) + 0.5) * cs;
    const double y0 = static_cast<double>(coord.y) * cs;
    const double y1 = (static_cast<double>(coord.y) + 1.0) * cs;

    switch (shape) {
      case TileCollisionShape::SolidBox:
        if (!IsSolidAt(grid, tileSet, coord.x, coord.y + 1, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y1}, {x1, y1}});
        }
        if (!IsSolidAt(grid, tileSet, coord.x, coord.y - 1, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y0}, {x1, y0}});
        }
        if (!IsSolidAt(grid, tileSet, coord.x - 1, coord.y, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y0}, {x0, y1}});
        }
        if (!IsSolidAt(grid, tileSet, coord.x + 1, coord.y, pz)) {
          segments.push_back(CollisionSegment2d{{x1, y0}, {x1, y1}});
        }
        break;
      case TileCollisionShape::RampUpRight:
        segments.push_back(CollisionSegment2d{{x0, y0}, {x1, y1}});
        if (!IsSolidAt(grid, tileSet, coord.x, coord.y - 1, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y0}, {x1, y0}});
        }
        if (!IsSolidAt(grid, tileSet, coord.x + 1, coord.y, pz)) {
          segments.push_back(CollisionSegment2d{{x1, y0}, {x1, y1}});
        }
        break;
      case TileCollisionShape::RampUpLeft:
        segments.push_back(CollisionSegment2d{{x0, y1}, {x1, y0}});
        if (!IsSolidAt(grid, tileSet, coord.x, coord.y - 1, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y0}, {x1, y0}});
        }
        if (!IsSolidAt(grid, tileSet, coord.x - 1, coord.y, pz)) {
          segments.push_back(CollisionSegment2d{{x0, y0}, {x0, y1}});
        }
        break;
      case TileCollisionShape::PlatformTop:
        segments.push_back(CollisionSegment2d{{x0, y1}, {x1, y1}});
        break;
      case TileCollisionShape::None: break;
    }
  }
  return segments;
}

EditorStatus TilePainter::applyBrush(EditorModel& model, int32_t centerX, int32_t centerZ,
                                     bool forceErase) const {
  const int32_t r = std::clamp(brushRadius, 0, 8);
  return applyRectangle(model, centerX - r, centerZ - r, centerX + r, centerZ + r, forceErase);
}

EditorStatus TilePainter::applyRectangle(EditorModel& model, int32_t x0, int32_t z0, int32_t x1,
                                         int32_t z1, bool forceErase) const {
  const int32_t minX = std::min(x0, x1);
  const int32_t maxX = std::max(x0, x1);
  const int32_t minZ = std::min(z0, z1);
  const int32_t maxZ = std::max(z0, z1);
  const int64_t area =
      static_cast<int64_t>(maxX - minX + 1) * static_cast<int64_t>(maxZ - minZ + 1);
  if (area > 4096) {
    return Unexpected(
        EditorError{EditorErrorCode::LimitExceeded, "Tile rectangle exceeds 4096 cells"});
  }

  const bool erasing = forceErase || tool == TilePaintTool::Erase;
  if (erasing) {
    std::vector<TileCoord> coords;
    coords.reserve(static_cast<size_t>(area));
    for (int32_t z = minZ; z <= maxZ; ++z) {
      for (int32_t x = minX; x <= maxX; ++x) {
        coords.push_back(TileCoord{x, heightLevel, z});
      }
    }
    return model.eraseTiles(std::move(coords));
  }

  if (selectedTileId.empty()) {
    return Unexpected(EditorError{EditorErrorCode::InvalidArgument, "No tile selected"});
  }
  std::vector<std::pair<TileCoord, TileCell>> batch;
  batch.reserve(static_cast<size_t>(area));
  const TileCell cell{selectedTileId, static_cast<uint8_t>(rotationSteps & 3u)};
  for (int32_t z = minZ; z <= maxZ; ++z) {
    for (int32_t x = minX; x <= maxX; ++x) {
      batch.emplace_back(TileCoord{x, heightLevel, z}, cell);
    }
  }
  return model.paintTiles(std::move(batch));
}

EditorStatus TilePainter::eraseCell(EditorModel& model, int32_t x, int32_t z) const {
  return model.eraseTiles({TileCoord{x, heightLevel, z}});
}

void TilePalettePanel::render(EditorModel& model, TilePainter& painter,
                              size_t collisionSegmentCount) {
  if (!ImGui::Begin(kEngineTilePaletteWindowName)) {
    ImGui::End();
    return;
  }
  const auto& theme = donner::editor::EditorTheme::Active();

  const std::array<std::pair<TilePaintTool, const char*>, 3> tools = {{
      {TilePaintTool::Brush, "Brush"},
      {TilePaintTool::Rectangle, "Rect"},
      {TilePaintTool::Erase, "Erase"},
  }};
  for (const auto& [mode, label] : tools) {
    const bool active = painter.tool == mode;
    if (active) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(theme.accentDefault));
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.accentInk));
    }
    if (ImGui::SmallButton(label)) {
      painter.tool = mode;
    }
    if (active) {
      ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, 4.0f);
  }
  ImGui::NewLine();

  ImGui::Separator();
  ImGui::Text("Rotation: %d deg", static_cast<int>(painter.rotationSteps) * 90);
  ImGui::SameLine();
  if (ImGui::SmallButton("Rotate 90")) {
    painter.rotateClockwise();
  }

  ImGui::SetNextItemWidth(110.0f);
  ImGui::InputInt("Height Level (Y)", &painter.heightLevel);
  painter.heightLevel = std::clamp(painter.heightLevel, -32, 32);

  ImGui::SetNextItemWidth(110.0f);
  ImGui::SliderInt("Brush Radius", &painter.brushRadius, 0, 4);

  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme.success),
                     "Play Plane Z=%d (%zu collision edges)", model.scene().tileGrid.playPlaneZ,
                     collisionSegmentCount);
  ImGui::Separator();

  const TileSetAsset& tileSet = model.tileSet();
  if (tileSet.tiles.empty()) {
    ImGui::TextDisabled("No tiles loaded.");
    if (ImGui::Button("Load Built-in Tile Set")) {
      model.setTileSet(MakeDefaultTileSet());
    }
    ImGui::End();
    return;
  }

  ImGui::TextDisabled("%s", tileSet.name.c_str());
  ImGui::BeginChild("##TilePaletteList", ImVec2(0.0f, 0.0f), false);
  for (const TilePaletteEntry& entry : tileSet.tiles) {
    ImGui::PushID(entry.id.c_str());
    const bool selected = painter.selectedTileId == entry.id;
    const ImVec4 swatch(entry.color[0], entry.color[1], entry.color[2], entry.color[3]);
    ImGui::ColorButton("##swatch", swatch, ImGuiColorEditFlags_NoTooltip, ImVec2(18.0f, 18.0f));
    ImGui::SameLine();
    const std::string rowLabel =
        entry.label + " [" + std::string(TileCollisionShapeName(entry.collision)) + "]";
    if (ImGui::Selectable(rowLabel.c_str(), selected)) {
      painter.selectedTileId = entry.id;
      if (painter.tool == TilePaintTool::Erase) {
        painter.tool = TilePaintTool::Brush;
      }
    }
    ImGui::PopID();
  }
  ImGui::EndChild();
  ImGui::End();
}

}  // namespace donner::engine
