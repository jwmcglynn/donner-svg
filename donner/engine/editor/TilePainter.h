#pragma once
/// @file
/// 3D tile painting tools (brush, rectangle, erase, rotate, height levels), play-plane 2D
/// collision outline computation, and the ImGui Tile Palette panel.

#include <cstdint>
#include <string>
#include <vector>

#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/SceneViewport.h"

namespace donner::engine {

/// Active sub-tool inside the tile painter.
enum class TilePaintTool : uint8_t {
  Brush,
  Rectangle,
  Erase,
};

/// Returns a built-in starter tile set with solid blocks, ramps, slabs, and pillars.
TileSetAsset MakeDefaultTileSet();

/**
 * Computes the merged 2D collision outline in the XY play plane (`z == grid.playPlaneZ`).
 *
 * Shared internal edges between adjacent solid tiles are suppressed so the outline traces the
 * true walkable/collidable silhouette of the stage.
 *
 * @param grid Authored 3D tile grid.
 * @param tileSet Tile palette definitions supplying per-tile collision shapes.
 * @return Play-plane 2D collision segments in world coordinates.
 */
std::vector<CollisionSegment2d> ComputePlayPlaneCollisionOutline(const TileGrid& grid,
                                                                 const TileSetAsset& tileSet);

/// Stateful tile painting controller that commits every stroke atomically through \ref EditorModel.
class TilePainter {
public:
  /// Active tile paint sub-tool.
  TilePaintTool tool = TilePaintTool::Brush;
  /// Currently selected tile ID from the active \ref TileSetAsset.
  std::string selectedTileId = "ground";
  /// 90-degree Y-axis rotation steps in `[0, 3]`.
  uint8_t rotationSteps = 0;
  /// Active integer Y height level for painting and erasing.
  int32_t heightLevel = 0;
  /// Brush half-extent in cells (`0` = 1x1 cell, `1` = 3x3 cells).
  int32_t brushRadius = 0;

  /// Rotates the active tile 90 degrees clockwise.
  void rotateClockwise() { rotationSteps = static_cast<uint8_t>((rotationSteps + 1u) & 3u); }

  /// Rotates the active tile 90 degrees counter-clockwise.
  void rotateCounterClockwise() { rotationSteps = static_cast<uint8_t>((rotationSteps + 3u) & 3u); }

  /// Applies the active brush (paint or erase) centered at `(centerX, heightLevel, centerZ)`.
  EditorStatus applyBrush(EditorModel& model, int32_t centerX, int32_t centerZ,
                          bool forceErase = false) const;

  /// Fills or erases an axis-aligned rectangle on \ref heightLevel between `(x0, z0)` and
  /// `(x1, z1)` inclusive as a single undoable command.
  EditorStatus applyRectangle(EditorModel& model, int32_t x0, int32_t z0, int32_t x1, int32_t z1,
                              bool forceErase = false) const;

  /// Erases a single cell at `(x, heightLevel, z)`.
  EditorStatus eraseCell(EditorModel& model, int32_t x, int32_t z) const;
};

/// ImGui `"Tile Palette"` panel exposing tile selection, tools, rotation, height levels, and
/// play-plane collision info.
class TilePalettePanel {
public:
  /// Renders the Tile Palette dock window.
  void render(EditorModel& model, TilePainter& painter, size_t collisionSegmentCount);
};

}  // namespace donner::engine
