#pragma once
/// @file
/// 3D scene viewport interface (\ref ISceneViewport), test recorder, software 3D preview
/// renderer, orbit/pan/zoom camera, picking, transform gizmos with snap, and ImGui Scene panel.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/engine/core/Math3d.h"
#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/EditorPanels.h"

namespace donner::engine {

/// Ray in 3D world space.
struct Ray3d {
  Vector3d origin;     //!< Ray origin.
  Vector3d direction;  //!< Unit direction vector.

  /// Intersects this ray with the horizontal plane `y = planeY`, returning distance `t >= 0`.
  std::optional<double> intersectPlaneY(double planeY) const;

  /// Intersects this ray with the vertical plane `z = planeZ`, returning distance `t >= 0`.
  std::optional<double> intersectPlaneZ(double planeZ) const;

  /// Slab intersection against an axis-aligned bounding box; returns hit distance `t >= 0`.
  std::optional<double> intersectAabb(const Vector3d& boxMin, const Vector3d& boxMax) const;

  /// Point along the ray at distance \p t.
  Vector3d at(double t) const { return origin + direction * t; }
};

/// Orbit/pan/zoom camera for the 3D scene viewport.
struct ViewportCamera {
  Vector3d target = {0.0, 0.5, 0.0};  //!< Look-at orbit center.
  double yawRadians = -0.55;          //!< Azimuth angle around +Y.
  double pitchRadians = 0.42;         //!< Elevation angle above the XZ plane.
  double distance = 12.0;             //!< Distance from \ref target to eye.
  double fovYDegrees = 40.0;          //!< Perspective vertical field of view.
  bool orthographic = false;          //!< True for parallel projection.
  double orthoHeight = 10.0;          //!< Visible world height when \ref orthographic is true.
  double nearZ = 0.1;                 //!< Near clip distance.
  double farZ = 200.0;                //!< Far clip distance.

  /// Eye position derived from target, yaw, pitch, and distance.
  Vector3d eyePosition() const;
  /// Unit forward vector pointing from eye toward \ref target.
  Vector3d forward() const;
  /// Unit right vector perpendicular to \ref forward and world +Y.
  Vector3d right() const;
  /// Unit camera up vector.
  Vector3d up() const;

  /// Rotates the camera around \ref target, clamping pitch to avoid gimbal flip.
  void orbit(double deltaYawRadians, double deltaPitchRadians);
  /// Translates \ref target along the camera right/up plane.
  void pan(double deltaPixelsX, double deltaPixelsY, double viewportHeight);
  /// Adjusts camera \ref distance (or \ref orthoHeight) smoothly within safe limits.
  void zoom(double scrollSteps);

  /// Projects a 3D world point to viewport pixel coordinates plus clip depth (`z > 0` in front).
  std::optional<Vector3d> project(const Vector3d& worldPoint, int width, int height) const;

  /// Unprojects a viewport pixel coordinate into a world-space \ref Ray3d.
  Ray3d screenToWorldRay(double screenX, double screenY, int width, int height) const;

  /// Equality operator.
  bool operator==(const ViewportCamera&) const = default;
};

/// Active axis of a transform gizmo handle.
enum class GizmoAxis : uint8_t {
  None,
  X,
  Y,
  Z,
  All,
};

/// Gizmo manipulation mode shown over the selected entity.
enum class GizmoMode : uint8_t {
  None,
  Move,
  Rotate,
  Scale,
};

/// Snap increments applied during gizmo drags and asset drops.
struct ViewportSnapSettings {
  bool enabled = true;         //!< Whether snapping is active.
  double gridStep = 0.5;       //!< Translation snap in world units.
  double angleDegrees = 15.0;  //!< Rotation snap in degrees.
  double scaleStep = 0.25;     //!< Scale snap increment.
};

/// One 2D line segment belonging to the play-plane collision outline.
struct CollisionSegment2d {
  Vector2d a;  //!< Start point in play-plane XY world coordinates.
  Vector2d b;  //!< End point in play-plane XY world coordinates.

  /// Equality operator.
  bool operator==(const CollisionSegment2d&) const = default;
};

/// Non-owning view over an RGBA8 pixel buffer (width * height * 4 bytes).
struct RgbaImageView {
  int width = 0;                    //!< Width in pixels.
  int height = 0;                   //!< Height in pixels.
  const uint8_t* pixels = nullptr;  //!< Tightly packed RGBA8 pixel data.

  /// True when dimensions are positive and \ref pixels is non-null.
  bool valid() const { return width > 0 && height > 0 && pixels != nullptr; }
};

/// Result of picking a screen pixel inside an \ref ISceneViewport.
struct ViewportPickResult {
  std::optional<StableId> entityId;    //!< Picked scene entity, if any.
  std::optional<TileCoord> tileCoord;  //!< Picked painted tile cell, if any.
  Vector3d worldPoint;                 //!< Closest hit position in world space.
  double distance = 0.0;               //!< Ray distance from camera origin.
};

/**
 * Abstract 3D scene viewport backend interface.
 *
 * Keeps the editor decoupled from any specific GPU 3D backend so tests can use
 * \ref RecordingSceneViewport, headless runs can use \ref SoftwareSceneViewport, and `render3d`
 * can plug in directly when joined.
 */
class ISceneViewport {
public:
  virtual ~ISceneViewport() = default;

  /// Begins a new frame of size \p width by \p height using \p camera.
  virtual void beginFrame(int width, int height, const ViewportCamera& camera) = 0;

  /// Draws the ground reference grid and highlights the play plane at \p playPlaneZ.
  virtual void drawGrid(double playPlaneZ, double cellSize, int halfExtent) = 0;

  /// Draws a 3D mesh entity.
  virtual void drawMesh(StableId id, const Matrix4d& worldFromLocal, std::string_view meshLabel,
                        const std::array<float, 4>& color, bool selected) = 0;

  /// Draws an upright SVG sprite card in the 3D scene.
  virtual void drawSvgCard(StableId id, const Matrix4d& worldFromLocal,
                           std::string_view svgAssetPath, double width, double height,
                           RgbaImageView rasterizedPreview, bool selected) = 0;

  /// Draws one placed tile at grid coordinate \p coord.
  virtual void drawTile(const TileCoord& coord, double cellSize, std::string_view tileId,
                        std::string_view builtinMesh, uint8_t rotationSteps,
                        const std::array<float, 4>& color, bool highlighted) = 0;

  /// Draws the 2D play-plane collision outline at \p playPlaneZ.
  virtual void drawCollisionOutline(const std::vector<CollisionSegment2d>& segments,
                                    double playPlaneZ) = 0;

  /// Draws the active transform gizmo handles at \p origin.
  virtual void drawGizmo(GizmoMode mode, const Vector3d& origin, GizmoAxis activeAxis) = 0;

  /// Finishes the current frame.
  virtual void endFrame() = 0;

  /// Picks the closest entity or tile under viewport pixel `(screenX, screenY)`.
  virtual std::optional<ViewportPickResult> pick(double screenX, double screenY) const = 0;

  /// Optional CPU RGBA8 framebuffer produced by the last frame (empty for non-raster backends).
  virtual RgbaImageView colorBuffer() const { return {}; }
};

/// Test implementation of \ref ISceneViewport that records every draw call and supports picking.
class RecordingSceneViewport final : public ISceneViewport {
public:
  /// Recorded grid draw parameters.
  struct GridCall {
    double playPlaneZ = 0.0;
    double cellSize = 1.0;
    int halfExtent = 0;
  };
  /// Recorded mesh draw parameters.
  struct MeshCall {
    StableId id;
    Matrix4d worldFromLocal;
    std::string meshLabel;
    std::array<float, 4> color{};
    bool selected = false;
  };
  /// Recorded SVG card draw parameters.
  struct SvgCardCall {
    StableId id;
    Matrix4d worldFromLocal;
    std::string svgAssetPath;
    double width = 1.0;
    double height = 1.0;
    bool hadPreviewPixels = false;
    bool selected = false;
  };
  /// Recorded tile draw parameters.
  struct TileCall {
    TileCoord coord;
    double cellSize = 1.0;
    std::string tileId;
    std::string builtinMesh;
    uint8_t rotationSteps = 0;
    std::array<float, 4> color{};
    bool highlighted = false;
  };
  /// Recorded gizmo draw parameters.
  struct GizmoCall {
    GizmoMode mode = GizmoMode::None;
    Vector3d origin;
    GizmoAxis activeAxis = GizmoAxis::None;
  };

  void beginFrame(int width, int height, const ViewportCamera& camera) override;
  void drawGrid(double playPlaneZ, double cellSize, int halfExtent) override;
  void drawMesh(StableId id, const Matrix4d& worldFromLocal, std::string_view meshLabel,
                const std::array<float, 4>& color, bool selected) override;
  void drawSvgCard(StableId id, const Matrix4d& worldFromLocal, std::string_view svgAssetPath,
                   double width, double height, RgbaImageView rasterizedPreview,
                   bool selected) override;
  void drawTile(const TileCoord& coord, double cellSize, std::string_view tileId,
                std::string_view builtinMesh, uint8_t rotationSteps,
                const std::array<float, 4>& color, bool highlighted) override;
  void drawCollisionOutline(const std::vector<CollisionSegment2d>& segments,
                            double playPlaneZ) override;
  void drawGizmo(GizmoMode mode, const Vector3d& origin, GizmoAxis activeAxis) override;
  void endFrame() override;
  std::optional<ViewportPickResult> pick(double screenX, double screenY) const override;

  int lastWidth = 0;
  int lastHeight = 0;
  ViewportCamera lastCamera;
  uint64_t frameCount = 0;
  std::vector<GridCall> grids;
  std::vector<MeshCall> meshes;
  std::vector<SvgCardCall> svgCards;
  std::vector<TileCall> tiles;
  std::vector<CollisionSegment2d> collisionSegments;
  double collisionPlaneZ = 0.0;
  std::vector<GizmoCall> gizmos;

private:
  struct PickBox {
    std::optional<StableId> entityId;
    std::optional<TileCoord> tileCoord;
    Vector3d boxMin;
    Vector3d boxMax;
  };
  std::vector<PickBox> pickBoxes_;
};

/// Lightweight CPU 3D preview renderer implementing \ref ISceneViewport into an RGBA8 buffer.
class SoftwareSceneViewport final : public ISceneViewport {
public:
  void beginFrame(int width, int height, const ViewportCamera& camera) override;
  void drawGrid(double playPlaneZ, double cellSize, int halfExtent) override;
  void drawMesh(StableId id, const Matrix4d& worldFromLocal, std::string_view meshLabel,
                const std::array<float, 4>& color, bool selected) override;
  void drawSvgCard(StableId id, const Matrix4d& worldFromLocal, std::string_view svgAssetPath,
                   double width, double height, RgbaImageView rasterizedPreview,
                   bool selected) override;
  void drawTile(const TileCoord& coord, double cellSize, std::string_view tileId,
                std::string_view builtinMesh, uint8_t rotationSteps,
                const std::array<float, 4>& color, bool highlighted) override;
  void drawCollisionOutline(const std::vector<CollisionSegment2d>& segments,
                            double playPlaneZ) override;
  void drawGizmo(GizmoMode mode, const Vector3d& origin, GizmoAxis activeAxis) override;
  void endFrame() override;
  std::optional<ViewportPickResult> pick(double screenX, double screenY) const override;
  RgbaImageView colorBuffer() const override;

private:
  struct Face3d {
    std::array<Vector3d, 4> verts;
    int vertCount = 4;
    std::array<uint8_t, 4> fillColor{};
    std::array<uint8_t, 4> outlineColor{};
    double sortDepth = 0.0;
    bool drawOutline = true;
  };
  struct Line3d {
    Vector3d a;
    Vector3d b;
    std::array<uint8_t, 4> color{};
    int thickness = 1;
    bool overlay = false;
  };
  struct Card3d {
    Vector3d center;
    double halfW = 0.75;
    double halfH = 1.0;
    std::vector<uint8_t> pixels;
    int imgW = 0;
    int imgH = 0;
    bool selected = false;
    double sortDepth = 0.0;
  };
  struct PickBox {
    std::optional<StableId> entityId;
    std::optional<TileCoord> tileCoord;
    Vector3d boxMin;
    Vector3d boxMax;
  };

  void addBoxFaces(const Matrix4d& worldFromLocal, const Vector3d& halfExtents,
                   const std::array<float, 4>& baseColor, bool selected);
  void addRampFaces(const Matrix4d& worldFromLocal, const Vector3d& halfExtents,
                    const std::array<float, 4>& baseColor, bool selected);
  void setPixelBlended(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
  void drawLine2d(int x0, int y0, int x1, int y1, const std::array<uint8_t, 4>& color,
                  int thickness);
  void fillPolygon2d(const std::vector<Vector2d>& pts, const std::array<uint8_t, 4>& color);

  int width_ = 0;
  int height_ = 0;
  ViewportCamera camera_;
  std::vector<uint8_t> pixels_;
  std::vector<Face3d> faces_;
  std::vector<Line3d> lines_;
  std::vector<Card3d> cards_;
  std::vector<PickBox> pickBoxes_;
};

/// Controller handling scene-view camera navigation, picking, snapped gizmo drags, and asset drops.
class SceneViewController {
public:
  /// Lookup returning rasterized RGBA pixels for an SVG asset path.
  using SvgPreviewLookup = std::function<RgbaImageView(std::string_view assetPath)>;

  /// Camera state.
  ViewportCamera& camera() { return camera_; }
  /// Const camera state.
  const ViewportCamera& camera() const { return camera_; }

  /// Snap settings for gizmos and drops.
  ViewportSnapSettings& snap() { return snap_; }
  /// Const snap settings.
  const ViewportSnapSettings& snap() const { return snap_; }

  /// Visibility flags.
  bool showGrid = true;
  bool showCollisionOutline = true;

  /// Moves camera target to focus on \p worldPoint.
  void focusOn(const Vector3d& worldPoint);

  /// Emits all scene geometry, tiles, SVG cards, collision outline, and active gizmo to \p
  /// viewport.
  void renderToViewport(const EditorModel& model, ISceneViewport& viewport, int width, int height,
                        EditorToolMode activeTool,
                        const std::vector<CollisionSegment2d>& collisionSegments,
                        const SvgPreviewLookup& svgLookup = {},
                        const EditorScene* overrideScene = nullptr) const;

  /// Picks at viewport pixel `(screenX, screenY)` and updates \p model selection.
  std::optional<ViewportPickResult> clickPick(EditorModel& model, const ISceneViewport& viewport,
                                              double screenX, double screenY,
                                              bool toggleMulti = false);

  /// Begins a gizmo drag on the currently selected entity.
  bool beginGizmoDrag(const EditorModel& model, EditorToolMode tool, GizmoAxis axis,
                      const Vector3d& startWorldPoint);

  /// Updates an active gizmo drag and returns the snapped preview transform.
  std::optional<Transform3D> updateGizmoDrag(const Vector3d& currentWorldPoint);

  /// Commits the active gizmo drag as a single \ref SetTransform3DCommand on \p model.
  EditorStatus commitGizmoDrag(EditorModel& model);

  /// Cancels any active gizmo drag without modifying \p model.
  void cancelGizmoDrag();

  /// True while a gizmo drag is in progress.
  bool isDraggingGizmo() const { return draggingGizmo_; }

  /// Active hovered or dragged gizmo axis.
  GizmoAxis activeAxis() const { return activeAxis_; }

  /// Instantiates a dragged asset onto the play/ground plane under `(screenX, screenY)`.
  EditorResult<StableId> handleAssetDrop(EditorModel& model, std::string_view assetPath,
                                         double screenX, double screenY, int width, int height);

  /// Computes a snapped value along an increment when snapping is enabled.
  static double SnapValue(double value, double step, bool enabled);

  /// Resolves the world transform of \p entity by walking its parent chain.
  static Matrix4d ComputeWorldFromLocal(const EditorScene& scene, const EditorSceneEntity& entity);

private:
  ViewportCamera camera_;
  ViewportSnapSettings snap_;
  bool draggingGizmo_ = false;
  EditorToolMode dragTool_ = EditorToolMode::Move;
  GizmoAxis activeAxis_ = GizmoAxis::None;
  StableId dragEntityId_;
  Transform3D dragStartTransform_;
  Transform3D dragPreviewTransform_;
  Vector3d dragStartWorldPoint_;
};

/// Callbacks for \ref SceneViewPanel.
struct SceneViewPanelCallbacks {
  std::function<ImTextureID(RgbaImageView)> uploadViewportTexture;
  std::function<void(std::string_view svgAssetPath)> onOpenSvgAsset;
  std::function<void(const TileCoord& coord, bool erase)> onTileClick;
};

/// ImGui `"Scene"` dock panel combining \ref SceneViewController and \ref ISceneViewport.
class SceneViewPanel {
public:
  /// Renders the Scene dock window, driving \p viewport and routing drags/drops through \p model.
  void render(EditorModel& model, ISceneViewport& viewport, EditorToolMode activeTool,
              const std::vector<CollisionSegment2d>& collisionSegments,
              const SceneViewController::SvgPreviewLookup& svgLookup = {},
              const SceneViewPanelCallbacks& callbacks = {},
              const EditorScene* overrideScene = nullptr);

  /// Controller owning camera, snap, and gizmo state.
  SceneViewController& controller() { return controller_; }
  /// Const controller access.
  const SceneViewController& controller() const { return controller_; }

private:
  SceneViewController controller_;
};

}  // namespace donner::engine
