#define IMGUI_DEFINE_MATH_OPERATORS
#include "donner/engine/editor/SceneViewport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "donner/editor/EditorTheme.h"
#include "donner/engine/editor/EngineDockLayout.h"

namespace donner::engine {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

std::array<uint8_t, 4> FloatColorToRgba8(const std::array<float, 4>& c, double lightScale = 1.0) {
  const auto toByte = [lightScale](float v) {
    const double scaled = std::clamp(static_cast<double>(v) * lightScale, 0.0, 1.0);
    return static_cast<uint8_t>(std::lround(scaled * 255.0));
  };
  return {
      toByte(c[0]), toByte(c[1]), toByte(c[2]),
      static_cast<uint8_t>(std::lround(std::clamp(static_cast<double>(c[3]), 0.0, 1.0) * 255.0))};
}

std::array<float, 4> ReadEntityColor(const EditorSceneEntity& entity) {
  const auto it = entity.components.find("MeshRenderer");
  if (it != entity.components.end()) {
    const auto colIt = it->second.find("color");
    if (colIt != it->second.end() && colIt->second.isArray() &&
        colIt->second.asArray()->size() == 4u) {
      std::array<float, 4> out = {0.82f, 0.85f, 0.90f, 1.0f};
      for (size_t i = 0; i < 4u; ++i) {
        out[i] = static_cast<float>((*colIt->second.asArray())[i].toDouble().value_or(1.0));
      }
      return out;
    }
  }
  return {0.72f, 0.78f, 0.86f, 1.0f};
}

GizmoMode ToolToGizmoMode(EditorToolMode tool) {
  switch (tool) {
    case EditorToolMode::Move: return GizmoMode::Move;
    case EditorToolMode::Rotate: return GizmoMode::Rotate;
    case EditorToolMode::Scale: return GizmoMode::Scale;
    case EditorToolMode::Select:
    case EditorToolMode::TilePaint: return GizmoMode::None;
  }
  return GizmoMode::None;
}

double QuantizeToonLight(double lambert) {
  if (lambert < 0.12) {
    return 0.56;
  }
  if (lambert < 0.58) {
    return 0.80;
  }
  return 1.0;
}

}  // namespace

std::optional<double> Ray3d::intersectPlaneY(double planeY) const {
  if (std::abs(direction.y) < 1e-8) {
    return std::nullopt;
  }
  const double t = (planeY - origin.y) / direction.y;
  if (t < 0.0 || !std::isfinite(t)) {
    return std::nullopt;
  }
  return t;
}

std::optional<double> Ray3d::intersectPlaneZ(double planeZ) const {
  if (std::abs(direction.z) < 1e-8) {
    return std::nullopt;
  }
  const double t = (planeZ - origin.z) / direction.z;
  if (t < 0.0 || !std::isfinite(t)) {
    return std::nullopt;
  }
  return t;
}

std::optional<double> Ray3d::intersectAabb(const Vector3d& boxMin, const Vector3d& boxMax) const {
  double tMin = 0.0;
  double tMax = std::numeric_limits<double>::infinity();
  const std::array<double, 3> orig = {origin.x, origin.y, origin.z};
  const std::array<double, 3> dir = {direction.x, direction.y, direction.z};
  const std::array<double, 3> bMin = {boxMin.x, boxMin.y, boxMin.z};
  const std::array<double, 3> bMax = {boxMax.x, boxMax.y, boxMax.z};

  for (size_t axis = 0; axis < 3u; ++axis) {
    if (std::abs(dir[axis]) < 1e-9) {
      if (orig[axis] < bMin[axis] || orig[axis] > bMax[axis]) {
        return std::nullopt;
      }
      continue;
    }
    const double invD = 1.0 / dir[axis];
    double t0 = (bMin[axis] - orig[axis]) * invD;
    double t1 = (bMax[axis] - orig[axis]) * invD;
    if (t0 > t1) {
      std::swap(t0, t1);
    }
    tMin = std::max(tMin, t0);
    tMax = std::min(tMax, t1);
    if (tMax < tMin) {
      return std::nullopt;
    }
  }
  return tMin;
}

Vector3d ViewportCamera::eyePosition() const {
  const double cosPitch = std::cos(pitchRadians);
  const Vector3d offset{
      distance * cosPitch * std::sin(yawRadians),
      distance * std::sin(pitchRadians),
      distance * cosPitch * std::cos(yawRadians),
  };
  return target + offset;
}

Vector3d ViewportCamera::forward() const {
  return (target - eyePosition()).normalized();
}

Vector3d ViewportCamera::right() const {
  const Vector3d fwd = forward();
  const Vector3d worldUp{0.0, 1.0, 0.0};
  const Vector3d r = fwd.cross(worldUp);
  if (r.length() < 1e-6) {
    return {1.0, 0.0, 0.0};
  }
  return r.normalized();
}

Vector3d ViewportCamera::up() const {
  return right().cross(forward()).normalized();
}

void ViewportCamera::orbit(double deltaYawRadians, double deltaPitchRadians) {
  yawRadians += deltaYawRadians;
  pitchRadians = std::clamp(pitchRadians + deltaPitchRadians, -1.45, 1.45);
}

void ViewportCamera::pan(double deltaPixelsX, double deltaPixelsY, double viewportHeight) {
  const double safeHeight = std::max(1.0, viewportHeight);
  const double worldHeight =
      orthographic ? orthoHeight : (2.0 * distance * std::tan(0.5 * fovYDegrees * kDegToRad));
  const double unitsPerPx = worldHeight / safeHeight;
  target = target - right() * (deltaPixelsX * unitsPerPx) + up() * (deltaPixelsY * unitsPerPx);
}

void ViewportCamera::zoom(double scrollSteps) {
  const double factor = std::pow(0.88, scrollSteps);
  if (orthographic) {
    orthoHeight = std::clamp(orthoHeight * factor, 1.0, 120.0);
  } else {
    distance = std::clamp(distance * factor, 1.5, 140.0);
  }
}

std::optional<Vector3d> ViewportCamera::project(const Vector3d& worldPoint, int width,
                                                int height) const {
  if (width <= 0 || height <= 0) {
    return std::nullopt;
  }
  const Vector3d rel = worldPoint - eyePosition();
  const Vector3d fwd = forward();
  const Vector3d rgt = right();
  const Vector3d u = up();

  const double depth = rel.dot(fwd);
  if (depth <= nearZ) {
    return std::nullopt;
  }
  const double cx = rel.dot(rgt);
  const double cy = rel.dot(u);
  const double aspect = static_cast<double>(width) / static_cast<double>(height);

  double ndcX = 0.0;
  double ndcY = 0.0;
  if (orthographic) {
    const double halfH = orthoHeight * 0.5;
    const double halfW = halfH * aspect;
    ndcX = cx / std::max(1e-6, halfW);
    ndcY = cy / std::max(1e-6, halfH);
  } else {
    const double tanHalfFov = std::tan(0.5 * fovYDegrees * kDegToRad);
    ndcY = cy / (depth * tanHalfFov);
    ndcX = cx / (depth * tanHalfFov * aspect);
  }

  const double px = (ndcX * 0.5 + 0.5) * static_cast<double>(width);
  const double py = (0.5 - ndcY * 0.5) * static_cast<double>(height);
  return Vector3d{px, py, depth};
}

Ray3d ViewportCamera::screenToWorldRay(double screenX, double screenY, int width,
                                       int height) const {
  const double w = std::max(1.0, static_cast<double>(width));
  const double h = std::max(1.0, static_cast<double>(height));
  const double ndcX = (screenX / w) * 2.0 - 1.0;
  const double ndcY = 1.0 - (screenY / h) * 2.0;
  const double aspect = w / h;

  const Vector3d eye = eyePosition();
  const Vector3d fwd = forward();
  const Vector3d rgt = right();
  const Vector3d u = up();

  if (orthographic) {
    const double halfH = orthoHeight * 0.5;
    const double halfW = halfH * aspect;
    const Vector3d orig = eye + rgt * (ndcX * halfW) + u * (ndcY * halfH);
    return Ray3d{orig, fwd};
  }

  const double tanHalfFov = std::tan(0.5 * fovYDegrees * kDegToRad);
  const Vector3d dir =
      (fwd + rgt * (ndcX * aspect * tanHalfFov) + u * (ndcY * tanHalfFov)).normalized();
  return Ray3d{eye, dir};
}

void RecordingSceneViewport::beginFrame(int width, int height, const ViewportCamera& camera) {
  lastWidth = width;
  lastHeight = height;
  lastCamera = camera;
  ++frameCount;
  grids.clear();
  meshes.clear();
  svgCards.clear();
  tiles.clear();
  collisionSegments.clear();
  gizmos.clear();
  pickBoxes_.clear();
}

void RecordingSceneViewport::drawGrid(double playPlaneZ, double cellSize, int halfExtent) {
  grids.push_back(GridCall{playPlaneZ, cellSize, halfExtent});
}

void RecordingSceneViewport::drawMesh(StableId id, const Matrix4d& worldFromLocal,
                                      std::string_view meshLabel, const std::array<float, 4>& color,
                                      bool selected) {
  meshes.push_back(MeshCall{id, worldFromLocal, std::string(meshLabel), color, selected});
  const Vector3d center = worldFromLocal.translation();
  const Vector3d half{0.55, 0.55, 0.55};
  pickBoxes_.push_back(PickBox{id, std::nullopt, center - half, center + half});
}

void RecordingSceneViewport::drawSvgCard(StableId id, const Matrix4d& worldFromLocal,
                                         std::string_view svgAssetPath, double width, double height,
                                         RgbaImageView rasterizedPreview, bool selected) {
  svgCards.push_back(SvgCardCall{id, worldFromLocal, std::string(svgAssetPath), width, height,
                                 rasterizedPreview.valid(), selected});
  const Vector3d base = worldFromLocal.translation();
  const Vector3d bMin{base.x - width * 0.5, base.y, base.z - 0.15};
  const Vector3d bMax{base.x + width * 0.5, base.y + height, base.z + 0.15};
  pickBoxes_.push_back(PickBox{id, std::nullopt, bMin, bMax});
}

void RecordingSceneViewport::drawTile(const TileCoord& coord, double cellSize,
                                      std::string_view tileId, std::string_view builtinMesh,
                                      uint8_t rotationSteps, const std::array<float, 4>& color,
                                      bool highlighted) {
  tiles.push_back(TileCall{coord, cellSize, std::string(tileId), std::string(builtinMesh),
                           rotationSteps, color, highlighted});
  const Vector3d c{coord.x * cellSize, coord.y * cellSize, coord.z * cellSize};
  const Vector3d half{cellSize * 0.5, cellSize * 0.5, cellSize * 0.5};
  pickBoxes_.push_back(PickBox{std::nullopt, coord, c - half, c + half});
}

void RecordingSceneViewport::drawCollisionOutline(const std::vector<CollisionSegment2d>& segments,
                                                  double playPlaneZ) {
  collisionSegments = segments;
  collisionPlaneZ = playPlaneZ;
}

void RecordingSceneViewport::drawGizmo(GizmoMode mode, const Vector3d& origin,
                                       GizmoAxis activeAxis) {
  gizmos.push_back(GizmoCall{mode, origin, activeAxis});
}

void RecordingSceneViewport::endFrame() {}

std::optional<ViewportPickResult> RecordingSceneViewport::pick(double screenX,
                                                               double screenY) const {
  if (lastWidth <= 0 || lastHeight <= 0) {
    return std::nullopt;
  }
  const Ray3d ray = lastCamera.screenToWorldRay(screenX, screenY, lastWidth, lastHeight);
  std::optional<ViewportPickResult> best;
  for (const PickBox& box : pickBoxes_) {
    const auto hit = ray.intersectAabb(box.boxMin, box.boxMax);
    if (!hit.has_value()) {
      continue;
    }
    if (!best.has_value() || *hit < best->distance) {
      best = ViewportPickResult{box.entityId, box.tileCoord, ray.at(*hit), *hit};
    }
  }
  return best;
}

void SoftwareSceneViewport::beginFrame(int width, int height, const ViewportCamera& camera) {
  width_ = std::clamp(width, 1, 2048);
  height_ = std::clamp(height, 1, 2048);
  camera_ = camera;
  pixels_.assign(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4u, 0u);
  faces_.clear();
  lines_.clear();
  cards_.clear();
  pickBoxes_.clear();

  for (int y = 0; y < height_; ++y) {
    const double t = static_cast<double>(y) / static_cast<double>(std::max(1, height_ - 1));
    const double band = std::floor(t * 5.0) / 5.0;
    const uint8_t r = static_cast<uint8_t>(26 + static_cast<int>(band * 16.0));
    const uint8_t g = static_cast<uint8_t>(31 + static_cast<int>(band * 18.0));
    const uint8_t b = static_cast<uint8_t>(42 + static_cast<int>(band * 20.0));
    for (int x = 0; x < width_; ++x) {
      const size_t idx =
          (static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)) * 4u;
      pixels_[idx + 0u] = r;
      pixels_[idx + 1u] = g;
      pixels_[idx + 2u] = b;
      pixels_[idx + 3u] = 255u;
    }
  }
}

void SoftwareSceneViewport::drawGrid(double playPlaneZ, double cellSize, int halfExtent) {
  const double step = std::max(0.1, cellSize);
  const double extent = static_cast<double>(halfExtent) * step;
  const std::array<uint8_t, 4> minorCol = {58, 66, 80, 180};
  const std::array<uint8_t, 4> axisXCol = {180, 74, 82, 220};
  const std::array<uint8_t, 4> playPlaneCol = {49, 198, 179, 240};

  for (int i = -halfExtent; i <= halfExtent; ++i) {
    const double coord = static_cast<double>(i) * step;
    const bool isPlayZ = std::abs(coord - playPlaneZ) < 1e-4;
    const auto zCol = isPlayZ ? playPlaneCol : (i == 0 ? axisXCol : minorCol);
    lines_.push_back(
        Line3d{{-extent, 0.0, coord}, {extent, 0.0, coord}, zCol, isPlayZ ? 2 : 1, false});
    lines_.push_back(Line3d{{coord, 0.0, -extent}, {coord, 0.0, extent}, minorCol, 1, false});
  }
}

void SoftwareSceneViewport::addBoxFaces(const Matrix4d& worldFromLocal, const Vector3d& h,
                                        const std::array<float, 4>& baseColor, bool selected) {
  const std::array<Vector3d, 8> corners = {{
      worldFromLocal.transformPosition({-h.x, -h.y, -h.z}),
      worldFromLocal.transformPosition({h.x, -h.y, -h.z}),
      worldFromLocal.transformPosition({h.x, h.y, -h.z}),
      worldFromLocal.transformPosition({-h.x, h.y, -h.z}),
      worldFromLocal.transformPosition({-h.x, -h.y, h.z}),
      worldFromLocal.transformPosition({h.x, -h.y, h.z}),
      worldFromLocal.transformPosition({h.x, h.y, h.z}),
      worldFromLocal.transformPosition({-h.x, h.y, h.z}),
  }};
  const std::array<std::array<int, 4>, 6> quads = {{
      {{4, 5, 6, 7}},
      {{1, 0, 3, 2}},
      {{3, 7, 6, 2}},
      {{0, 1, 5, 4}},
      {{5, 1, 2, 6}},
      {{0, 4, 7, 3}},
  }};
  const Vector3d lightDir = Vector3d{-0.45, -1.0, -0.35}.normalized();
  const Vector3d eye = camera_.eyePosition();
  const Vector3d fwd = camera_.forward();
  const std::array<uint8_t, 4> outline = selected ? std::array<uint8_t, 4>{49, 198, 179, 255}
                                                  : std::array<uint8_t, 4>{26, 29, 38, 255};

  for (const auto& q : quads) {
    const Vector3d& a = corners[q[0]];
    const Vector3d& b = corners[q[1]];
    const Vector3d& c = corners[q[2]];
    const Vector3d& d = corners[q[3]];
    const Vector3d normal = (b - a).cross(c - a).normalized();
    const Vector3d center = (a + b + c + d) * 0.25;
    if (normal.dot(eye - center) <= 0.0) {
      continue;
    }
    const double lambert = std::max(0.0, normal.dot(lightDir * -1.0));
    const double toon = QuantizeToonLight(lambert);
    Face3d face;
    face.verts = {a, b, c, d};
    face.vertCount = 4;
    face.fillColor = FloatColorToRgba8(baseColor, toon);
    face.outlineColor = outline;
    face.sortDepth = (center - eye).dot(fwd);
    faces_.push_back(face);
  }
}

void SoftwareSceneViewport::addRampFaces(const Matrix4d& worldFromLocal, const Vector3d& h,
                                         const std::array<float, 4>& baseColor, bool selected) {
  const Vector3d p0 = worldFromLocal.transformPosition({-h.x, -h.y, -h.z});
  const Vector3d p1 = worldFromLocal.transformPosition({h.x, -h.y, -h.z});
  const Vector3d p2 = worldFromLocal.transformPosition({h.x, h.y, -h.z});
  const Vector3d p3 = worldFromLocal.transformPosition({-h.x, -h.y, h.z});
  const Vector3d p4 = worldFromLocal.transformPosition({h.x, -h.y, h.z});
  const Vector3d p5 = worldFromLocal.transformPosition({h.x, h.y, h.z});
  const Vector3d lightDir = Vector3d{-0.45, -1.0, -0.35}.normalized();
  const Vector3d eye = camera_.eyePosition();
  const Vector3d fwd = camera_.forward();
  const std::array<uint8_t, 4> outline = selected ? std::array<uint8_t, 4>{49, 198, 179, 255}
                                                  : std::array<uint8_t, 4>{26, 29, 38, 255};

  const auto pushFace = [&](const std::array<Vector3d, 4>& pts, int count) {
    const Vector3d normal = (pts[1] - pts[0]).cross(pts[2] - pts[0]).normalized();
    Vector3d center = Vector3d::Zero();
    for (int i = 0; i < count; ++i) {
      center = center + pts[i];
    }
    center = center * (1.0 / static_cast<double>(count));
    const double lambert = std::max(0.0, std::abs(normal.dot(lightDir)));
    Face3d f;
    f.verts = pts;
    f.vertCount = count;
    f.fillColor = FloatColorToRgba8(baseColor, QuantizeToonLight(lambert));
    f.outlineColor = outline;
    f.sortDepth = (center - eye).dot(fwd);
    faces_.push_back(f);
  };

  pushFace({p3, p4, p5, p3}, 3);
  pushFace({p0, p2, p1, p0}, 3);
  pushFace({p0, p3, p5, p2}, 4);
  pushFace({p1, p2, p5, p4}, 4);
}

void SoftwareSceneViewport::drawMesh(StableId id, const Matrix4d& worldFromLocal,
                                     std::string_view meshLabel, const std::array<float, 4>& color,
                                     bool selected) {
  (void)meshLabel;
  const Vector3d half{0.45, 0.45, 0.45};
  addBoxFaces(worldFromLocal, half, color, selected);
  const Vector3d center = worldFromLocal.translation();
  pickBoxes_.push_back(PickBox{id, std::nullopt, center - half, center + half});
}

void SoftwareSceneViewport::drawSvgCard(StableId id, const Matrix4d& worldFromLocal,
                                        std::string_view svgAssetPath, double width, double height,
                                        RgbaImageView rasterizedPreview, bool selected) {
  (void)svgAssetPath;
  const Vector3d base = worldFromLocal.translation();
  const Vector3d center = {base.x, base.y + height * 0.5, base.z};
  Card3d card;
  card.center = center;
  card.halfW = width * 0.5;
  card.halfH = height * 0.5;
  card.selected = selected;
  card.sortDepth = (center - camera_.eyePosition()).dot(camera_.forward());
  if (rasterizedPreview.valid()) {
    card.imgW = rasterizedPreview.width;
    card.imgH = rasterizedPreview.height;
    const size_t byteCount = static_cast<size_t>(card.imgW) * static_cast<size_t>(card.imgH) * 4u;
    card.pixels.assign(rasterizedPreview.pixels, rasterizedPreview.pixels + byteCount);
  }
  cards_.push_back(std::move(card));
  pickBoxes_.push_back(PickBox{id,
                               std::nullopt,
                               {base.x - width * 0.5, base.y, base.z - 0.15},
                               {base.x + width * 0.5, base.y + height, base.z + 0.15}});
}

void SoftwareSceneViewport::drawTile(const TileCoord& coord, double cellSize,
                                     std::string_view tileId, std::string_view builtinMesh,
                                     uint8_t rotationSteps, const std::array<float, 4>& color,
                                     bool highlighted) {
  (void)tileId;
  const bool isSlab = builtinMesh == "slab";
  const double heightFactor = isSlab ? 0.25 : 0.5;
  const double centerY =
      isSlab ? (coord.y * cellSize + cellSize * 0.75) : (coord.y * cellSize + cellSize * 0.5);
  const Vector3d center{coord.x * cellSize, centerY, coord.z * cellSize};
  const Quaterniond rot =
      Quaterniond::FromAxisAngle({0.0, 1.0, 0.0}, static_cast<double>(rotationSteps) * kPi * 0.5);
  const Matrix4d xform = Matrix4d::FromTrs(center, rot, Vector3d::One());
  const Vector3d half{cellSize * 0.5, cellSize * heightFactor, cellSize * 0.5};
  if (builtinMesh == "ramp") {
    addRampFaces(xform, half, color, highlighted);
  } else {
    addBoxFaces(xform, half, color, highlighted);
  }
  pickBoxes_.push_back(PickBox{std::nullopt, coord,
                               center - Vector3d{cellSize * 0.5, cellSize * 0.5, cellSize * 0.5},
                               center + Vector3d{cellSize * 0.5, cellSize * 0.5, cellSize * 0.5}});
}

void SoftwareSceneViewport::drawCollisionOutline(const std::vector<CollisionSegment2d>& segments,
                                                 double playPlaneZ) {
  const std::array<uint8_t, 4> col = {63, 224, 152, 255};
  for (const CollisionSegment2d& seg : segments) {
    lines_.push_back(Line3d{{seg.a.x, seg.a.y, playPlaneZ + 0.02},
                            {seg.b.x, seg.b.y, playPlaneZ + 0.02},
                            col,
                            2,
                            true});
  }
}

void SoftwareSceneViewport::drawGizmo(GizmoMode mode, const Vector3d& origin,
                                      GizmoAxis activeAxis) {
  if (mode == GizmoMode::None) {
    return;
  }
  const double len = std::max(0.8, camera_.distance * 0.14);
  const std::array<uint8_t, 4> xCol = activeAxis == GizmoAxis::X
                                          ? std::array<uint8_t, 4>{255, 224, 96, 255}
                                          : std::array<uint8_t, 4>{240, 97, 106, 255};
  const std::array<uint8_t, 4> yCol = activeAxis == GizmoAxis::Y
                                          ? std::array<uint8_t, 4>{255, 224, 96, 255}
                                          : std::array<uint8_t, 4>{63, 185, 132, 255};
  const std::array<uint8_t, 4> zCol = activeAxis == GizmoAxis::Z
                                          ? std::array<uint8_t, 4>{255, 224, 96, 255}
                                          : std::array<uint8_t, 4>{76, 141, 246, 255};
  lines_.push_back(Line3d{origin, origin + Vector3d{len, 0.0, 0.0}, xCol, 3, true});
  lines_.push_back(Line3d{origin, origin + Vector3d{0.0, len, 0.0}, yCol, 3, true});
  lines_.push_back(Line3d{origin, origin + Vector3d{0.0, 0.0, len}, zCol, 3, true});
}

void SoftwareSceneViewport::setPixelBlended(int x, int y, uint8_t r, uint8_t g, uint8_t b,
                                            uint8_t a) {
  if (x < 0 || y < 0 || x >= width_ || y >= height_ || a == 0) {
    return;
  }
  const size_t idx =
      (static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)) * 4u;
  if (a == 255u) {
    pixels_[idx + 0u] = r;
    pixels_[idx + 1u] = g;
    pixels_[idx + 2u] = b;
    pixels_[idx + 3u] = 255u;
    return;
  }
  const float alpha = static_cast<float>(a) / 255.0f;
  const float inv = 1.0f - alpha;
  pixels_[idx + 0u] = static_cast<uint8_t>(r * alpha + pixels_[idx + 0u] * inv);
  pixels_[idx + 1u] = static_cast<uint8_t>(g * alpha + pixels_[idx + 1u] * inv);
  pixels_[idx + 2u] = static_cast<uint8_t>(b * alpha + pixels_[idx + 2u] * inv);
  pixels_[idx + 3u] = 255u;
}

void SoftwareSceneViewport::drawLine2d(int x0, int y0, int x1, int y1,
                                       const std::array<uint8_t, 4>& color, int thickness) {
  int dx = std::abs(x1 - x0);
  int sx = x0 < x1 ? 1 : -1;
  int dy = -std::abs(y1 - y0);
  int sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  const int radius = std::max(0, thickness / 2);
  int steps = 0;
  const int maxSteps = (width_ + height_) * 4;
  while (steps++ < maxSteps) {
    for (int oy = -radius; oy <= radius; ++oy) {
      for (int ox = -radius; ox <= radius; ++ox) {
        setPixelBlended(x0 + ox, y0 + oy, color[0], color[1], color[2], color[3]);
      }
    }
    if (x0 == x1 && y0 == y1) {
      break;
    }
    const int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

void SoftwareSceneViewport::fillPolygon2d(const std::vector<Vector2d>& pts,
                                          const std::array<uint8_t, 4>& color) {
  if (pts.size() < 3u) {
    return;
  }
  double minY = pts[0].y;
  double maxY = pts[0].y;
  for (const Vector2d& p : pts) {
    minY = std::min(minY, p.y);
    maxY = std::max(maxY, p.y);
  }
  const int yStart = std::max(0, static_cast<int>(std::floor(minY)));
  const int yEnd = std::min(height_ - 1, static_cast<int>(std::ceil(maxY)));
  std::vector<double> xs;
  for (int y = yStart; y <= yEnd; ++y) {
    const double scanY = static_cast<double>(y) + 0.5;
    xs.clear();
    for (size_t i = 0; i < pts.size(); ++i) {
      const Vector2d& a = pts[i];
      const Vector2d& b = pts[(i + 1u) % pts.size()];
      if ((a.y <= scanY && b.y > scanY) || (b.y <= scanY && a.y > scanY)) {
        const double t = (scanY - a.y) / (b.y - a.y);
        xs.push_back(a.x + t * (b.x - a.x));
      }
    }
    std::sort(xs.begin(), xs.end());
    for (size_t i = 0; i + 1u < xs.size(); i += 2u) {
      const int x0 = std::max(0, static_cast<int>(std::ceil(xs[i])));
      const int x1 = std::min(width_ - 1, static_cast<int>(std::floor(xs[i + 1u])));
      for (int x = x0; x <= x1; ++x) {
        setPixelBlended(x, y, color[0], color[1], color[2], color[3]);
      }
    }
  }
}

void SoftwareSceneViewport::endFrame() {
  for (const Line3d& line : lines_) {
    if (line.overlay) {
      continue;
    }
    const auto pa = camera_.project(line.a, width_, height_);
    const auto pb = camera_.project(line.b, width_, height_);
    if (pa.has_value() && pb.has_value()) {
      drawLine2d(static_cast<int>(std::lround(pa->x)), static_cast<int>(std::lround(pa->y)),
                 static_cast<int>(std::lround(pb->x)), static_cast<int>(std::lround(pb->y)),
                 line.color, line.thickness);
    }
  }

  std::sort(faces_.begin(), faces_.end(),
            [](const Face3d& a, const Face3d& b) { return a.sortDepth > b.sortDepth; });
  for (const Face3d& face : faces_) {
    std::vector<Vector2d> projected;
    projected.reserve(static_cast<size_t>(face.vertCount));
    bool ok = true;
    for (int i = 0; i < face.vertCount; ++i) {
      const auto p = camera_.project(face.verts[static_cast<size_t>(i)], width_, height_);
      if (!p.has_value()) {
        ok = false;
        break;
      }
      projected.emplace_back(p->x, p->y);
    }
    if (!ok) {
      continue;
    }
    fillPolygon2d(projected, face.fillColor);
    if (face.drawOutline) {
      for (size_t i = 0; i < projected.size(); ++i) {
        const Vector2d& a = projected[i];
        const Vector2d& b = projected[(i + 1u) % projected.size()];
        drawLine2d(static_cast<int>(std::lround(a.x)), static_cast<int>(std::lround(a.y)),
                   static_cast<int>(std::lround(b.x)), static_cast<int>(std::lround(b.y)),
                   face.outlineColor, 1);
      }
    }
  }

  std::sort(cards_.begin(), cards_.end(),
            [](const Card3d& a, const Card3d& b) { return a.sortDepth > b.sortDepth; });
  const Vector3d right = camera_.right();
  const Vector3d up{0.0, 1.0, 0.0};
  for (const Card3d& card : cards_) {
    const auto tl =
        camera_.project(card.center - right * card.halfW + up * card.halfH, width_, height_);
    const auto br =
        camera_.project(card.center + right * card.halfW - up * card.halfH, width_, height_);
    if (!tl.has_value() || !br.has_value()) {
      continue;
    }
    const int minX = std::max(0, static_cast<int>(std::floor(std::min(tl->x, br->x))));
    const int maxX = std::min(width_ - 1, static_cast<int>(std::ceil(std::max(tl->x, br->x))));
    const int minY = std::max(0, static_cast<int>(std::floor(std::min(tl->y, br->y))));
    const int maxY = std::min(height_ - 1, static_cast<int>(std::ceil(std::max(tl->y, br->y))));
    const int spanW = std::max(1, maxX - minX);
    const int spanH = std::max(1, maxY - minY);
    if (!card.pixels.empty() && card.imgW > 0 && card.imgH > 0) {
      for (int y = minY; y <= maxY; ++y) {
        const int sy = std::clamp(((y - minY) * card.imgH) / spanH, 0, card.imgH - 1);
        for (int x = minX; x <= maxX; ++x) {
          const int sx = std::clamp(((x - minX) * card.imgW) / spanW, 0, card.imgW - 1);
          const size_t sIdx =
              (static_cast<size_t>(sy) * static_cast<size_t>(card.imgW) + static_cast<size_t>(sx)) *
              4u;
          setPixelBlended(x, y, card.pixels[sIdx + 0u], card.pixels[sIdx + 1u],
                          card.pixels[sIdx + 2u], card.pixels[sIdx + 3u]);
        }
      }
    } else {
      for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
          setPixelBlended(x, y, 49, 198, 179, 180);
        }
      }
    }
    if (card.selected) {
      const std::array<uint8_t, 4> sel = {49, 198, 179, 255};
      drawLine2d(minX, minY, maxX, minY, sel, 2);
      drawLine2d(maxX, minY, maxX, maxY, sel, 2);
      drawLine2d(maxX, maxY, minX, maxY, sel, 2);
      drawLine2d(minX, maxY, minX, minY, sel, 2);
    }
  }

  for (const Line3d& line : lines_) {
    if (!line.overlay) {
      continue;
    }
    const auto pa = camera_.project(line.a, width_, height_);
    const auto pb = camera_.project(line.b, width_, height_);
    if (pa.has_value() && pb.has_value()) {
      drawLine2d(static_cast<int>(std::lround(pa->x)), static_cast<int>(std::lround(pa->y)),
                 static_cast<int>(std::lround(pb->x)), static_cast<int>(std::lround(pb->y)),
                 line.color, line.thickness);
    }
  }
}

std::optional<ViewportPickResult> SoftwareSceneViewport::pick(double screenX,
                                                              double screenY) const {
  if (width_ <= 0 || height_ <= 0) {
    return std::nullopt;
  }
  const Ray3d ray = camera_.screenToWorldRay(screenX, screenY, width_, height_);
  std::optional<ViewportPickResult> best;
  for (const PickBox& box : pickBoxes_) {
    const auto hit = ray.intersectAabb(box.boxMin, box.boxMax);
    if (!hit.has_value()) {
      continue;
    }
    if (!best.has_value() || *hit < best->distance) {
      best = ViewportPickResult{box.entityId, box.tileCoord, ray.at(*hit), *hit};
    }
  }
  return best;
}

RgbaImageView SoftwareSceneViewport::colorBuffer() const {
  return RgbaImageView{width_, height_, pixels_.empty() ? nullptr : pixels_.data()};
}

void SceneViewController::focusOn(const Vector3d& worldPoint) {
  camera_.target = worldPoint;
}

double SceneViewController::SnapValue(double value, double step, bool enabled) {
  if (!enabled || step <= 0.0 || !std::isfinite(step)) {
    return value;
  }
  return std::round(value / step) * step;
}

Matrix4d SceneViewController::ComputeWorldFromLocal(const EditorScene& scene,
                                                    const EditorSceneEntity& entity) {
  Matrix4d result =
      entity.transform3d.has_value() ? entity.transform3d->parentFromLocal() : Matrix4d::Identity();
  std::optional<StableId> parentId = entity.parent;
  size_t guard = 0;
  while (parentId.has_value() && guard < EditorSceneLimits{}.maxDepth) {
    const EditorSceneEntity* parent = scene.find(*parentId);
    if (parent == nullptr) {
      break;
    }
    if (parent->transform3d.has_value()) {
      result = result * parent->transform3d->parentFromLocal();
    }
    parentId = parent->parent;
    ++guard;
  }
  return result;
}

void SceneViewController::renderToViewport(const EditorModel& model, ISceneViewport& viewport,
                                           int width, int height, EditorToolMode activeTool,
                                           const std::vector<CollisionSegment2d>& collisionSegments,
                                           const SvgPreviewLookup& svgLookup,
                                           const EditorScene* overrideScene) const {
  const EditorScene& scene = overrideScene != nullptr ? *overrideScene : model.scene();
  viewport.beginFrame(width, height, camera_);

  const double playPlaneZ =
      static_cast<double>(scene.tileGrid.playPlaneZ) * scene.tileGrid.cellSize;
  if (showGrid) {
    viewport.drawGrid(playPlaneZ, scene.tileGrid.cellSize, 10);
  }

  for (const auto& [coord, cell] : scene.tileGrid.cells) {
    std::string builtinMesh = "cube";
    std::array<float, 4> color = {0.58f, 0.68f, 0.78f, 1.0f};
    if (const TilePaletteEntry* def = model.tileSet().find(cell.tileId)) {
      if (!def->builtinMesh.empty()) {
        builtinMesh = def->builtinMesh;
      }
      color = def->color;
    }
    viewport.drawTile(
        coord, scene.tileGrid.cellSize, cell.tileId, builtinMesh, cell.rotationSteps, color,
        coord.z == scene.tileGrid.playPlaneZ && activeTool == EditorToolMode::TilePaint);
  }

  for (const EditorSceneEntity& entity : scene.entities) {
    Matrix4d worldFromLocal = ComputeWorldFromLocal(scene, entity);
    if (draggingGizmo_ && entity.id == dragEntityId_) {
      EditorSceneEntity temp = entity;
      temp.transform3d = dragPreviewTransform_;
      worldFromLocal = ComputeWorldFromLocal(scene, temp);
    }
    const bool selected = model.isSelected(entity.id);

    const auto svgIt = entity.components.find("SvgSprite");
    if (svgIt != entity.components.end()) {
      std::string assetPath;
      double cardW = 1.5;
      double cardH = 2.0;
      if (const auto it = svgIt->second.find("asset");
          it != svgIt->second.end() && it->second.isString()) {
        assetPath = *it->second.asString();
      }
      if (const auto it = svgIt->second.find("width");
          it != svgIt->second.end() && it->second.toDouble()) {
        cardW = *it->second.toDouble();
      }
      if (const auto it = svgIt->second.find("height");
          it != svgIt->second.end() && it->second.toDouble()) {
        cardH = *it->second.toDouble();
      }
      RgbaImageView preview;
      if (svgLookup && !assetPath.empty()) {
        preview = svgLookup(assetPath);
      }
      viewport.drawSvgCard(entity.id, worldFromLocal, assetPath, cardW, cardH, preview, selected);
      continue;
    }

    const auto meshIt = entity.components.find("MeshRenderer");
    if (meshIt == entity.components.end() && !scene.childrenOf(entity.id).empty()) {
      continue;
    }
    std::string meshLabel = entity.name;
    if (meshIt != entity.components.end()) {
      if (const auto it = meshIt->second.find("meshAsset");
          it != meshIt->second.end() && it->second.isString()) {
        meshLabel = *it->second.asString();
      }
    }
    viewport.drawMesh(entity.id, worldFromLocal, meshLabel, ReadEntityColor(entity), selected);
  }

  if (showCollisionOutline && !collisionSegments.empty()) {
    viewport.drawCollisionOutline(collisionSegments, playPlaneZ);
  }

  const GizmoMode gizmoMode = ToolToGizmoMode(activeTool);
  if (gizmoMode != GizmoMode::None) {
    if (const auto selId = model.primarySelection()) {
      if (const EditorSceneEntity* sel = scene.find(*selId)) {
        const Vector3d origin = draggingGizmo_ && *selId == dragEntityId_
                                    ? dragPreviewTransform_.position
                                    : ComputeWorldFromLocal(scene, *sel).translation();
        viewport.drawGizmo(gizmoMode, origin, activeAxis_);
      }
    }
  }

  viewport.endFrame();
}

std::optional<ViewportPickResult> SceneViewController::clickPick(EditorModel& model,
                                                                 const ISceneViewport& viewport,
                                                                 double screenX, double screenY,
                                                                 bool toggleMulti) {
  const auto hit = viewport.pick(screenX, screenY);
  if (!hit.has_value()) {
    if (!toggleMulti) {
      model.clearSelection();
    }
    return std::nullopt;
  }
  if (hit->entityId.has_value()) {
    if (toggleMulti) {
      model.toggleSelection(*hit->entityId);
    } else {
      model.selectOnly(*hit->entityId);
    }
  }
  return hit;
}

bool SceneViewController::beginGizmoDrag(const EditorModel& model, EditorToolMode tool,
                                         GizmoAxis axis, const Vector3d& startWorldPoint) {
  if (ToolToGizmoMode(tool) == GizmoMode::None || axis == GizmoAxis::None) {
    return false;
  }
  const auto selId = model.primarySelection();
  if (!selId.has_value()) {
    return false;
  }
  const EditorSceneEntity* ent = model.scene().find(*selId);
  if (ent == nullptr) {
    return false;
  }
  draggingGizmo_ = true;
  dragTool_ = tool;
  activeAxis_ = axis;
  dragEntityId_ = *selId;
  dragStartTransform_ = ent->transform3d.value_or(Transform3D{});
  dragPreviewTransform_ = dragStartTransform_;
  dragStartWorldPoint_ = startWorldPoint;
  return true;
}

std::optional<Transform3D> SceneViewController::updateGizmoDrag(const Vector3d& currentWorldPoint) {
  if (!draggingGizmo_) {
    return std::nullopt;
  }
  const Vector3d rawDelta = currentWorldPoint - dragStartWorldPoint_;
  Transform3D next = dragStartTransform_;

  if (dragTool_ == EditorToolMode::Move) {
    Vector3d axisDelta = Vector3d::Zero();
    if (activeAxis_ == GizmoAxis::X || activeAxis_ == GizmoAxis::All) {
      axisDelta.x = SnapValue(rawDelta.x, snap_.gridStep, snap_.enabled);
    }
    if (activeAxis_ == GizmoAxis::Y || activeAxis_ == GizmoAxis::All) {
      axisDelta.y = SnapValue(rawDelta.y, snap_.gridStep, snap_.enabled);
    }
    if (activeAxis_ == GizmoAxis::Z || activeAxis_ == GizmoAxis::All) {
      axisDelta.z = SnapValue(rawDelta.z, snap_.gridStep, snap_.enabled);
    }
    next.position = dragStartTransform_.position + axisDelta;
  } else if (dragTool_ == EditorToolMode::Rotate) {
    const double degrees =
        SnapValue((rawDelta.x + rawDelta.y) * 30.0, snap_.angleDegrees, snap_.enabled);
    Vector3d axis{0.0, 1.0, 0.0};
    if (activeAxis_ == GizmoAxis::X) {
      axis = {1.0, 0.0, 0.0};
    }
    if (activeAxis_ == GizmoAxis::Z) {
      axis = {0.0, 0.0, 1.0};
    }
    const Quaterniond deltaRot = Quaterniond::FromAxisAngle(axis, degrees * kDegToRad);
    next.rotation = (deltaRot * dragStartTransform_.rotation).normalized();
  } else if (dragTool_ == EditorToolMode::Scale) {
    const double d = SnapValue(rawDelta.x + rawDelta.y, snap_.scaleStep, snap_.enabled);
    if (activeAxis_ == GizmoAxis::X || activeAxis_ == GizmoAxis::All) {
      next.scale.x = std::max(0.05, dragStartTransform_.scale.x + d);
    }
    if (activeAxis_ == GizmoAxis::Y || activeAxis_ == GizmoAxis::All) {
      next.scale.y = std::max(0.05, dragStartTransform_.scale.y + d);
    }
    if (activeAxis_ == GizmoAxis::Z || activeAxis_ == GizmoAxis::All) {
      next.scale.z = std::max(0.05, dragStartTransform_.scale.z + d);
    }
  }

  dragPreviewTransform_ = next;
  return next;
}

EditorStatus SceneViewController::commitGizmoDrag(EditorModel& model) {
  if (!draggingGizmo_) {
    return {};
  }
  const StableId id = dragEntityId_;
  const Transform3D finalTransform = dragPreviewTransform_;
  draggingGizmo_ = false;
  activeAxis_ = GizmoAxis::None;
  if (finalTransform == dragStartTransform_) {
    return {};
  }
  return model.setTransform3D(id, finalTransform);
}

void SceneViewController::cancelGizmoDrag() {
  draggingGizmo_ = false;
  activeAxis_ = GizmoAxis::None;
}

EditorResult<StableId> SceneViewController::handleAssetDrop(EditorModel& model,
                                                            std::string_view assetPath,
                                                            double screenX, double screenY,
                                                            int width, int height) {
  const Ray3d ray = camera_.screenToWorldRay(screenX, screenY, width, height);
  Vector3d dropPos = Vector3d::Zero();
  if (const auto hitY = ray.intersectPlaneY(0.0)) {
    dropPos = ray.at(*hitY);
  } else if (const auto hitZ = ray.intersectPlaneZ(model.scene().tileGrid.playPlaneZ *
                                                   model.scene().tileGrid.cellSize)) {
    dropPos = ray.at(*hitZ);
  }
  dropPos.x = SnapValue(dropPos.x, snap_.gridStep, snap_.enabled);
  dropPos.z = SnapValue(dropPos.z, snap_.gridStep, snap_.enabled);
  return model.instantiateAsset(std::string(assetPath), dropPos);
}

void SceneViewPanel::render(EditorModel& model, ISceneViewport& viewport, EditorToolMode activeTool,
                            const std::vector<CollisionSegment2d>& collisionSegments,
                            const SceneViewController::SvgPreviewLookup& svgLookup,
                            const SceneViewPanelCallbacks& callbacks,
                            const EditorScene* overrideScene) {
  if (!ImGui::Begin(kEngineSceneViewWindowName)) {
    ImGui::End();
    return;
  }

  if (ImGui::SmallButton(controller_.camera().orthographic ? "Ortho" : "Persp")) {
    controller_.camera().orthographic = !controller_.camera().orthographic;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Play Plane")) {
    controller_.camera().yawRadians = 0.0;
    controller_.camera().pitchRadians = 0.14;
    controller_.camera().distance = 13.0;
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Iso 3D")) {
    controller_.camera().yawRadians = -0.55;
    controller_.camera().pitchRadians = 0.42;
    controller_.camera().distance = 12.0;
  }
  ImGui::SameLine();
  ImGui::Checkbox("Grid", &controller_.showGrid);
  ImGui::SameLine();
  ImGui::Checkbox("Collision", &controller_.showCollisionOutline);
  ImGui::SameLine();
  ImGui::Checkbox("Snap", &controller_.snap().enabled);

  ImGui::Separator();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const int vpW = std::max(64, static_cast<int>(avail.x));
  const int vpH = std::max(64, static_cast<int>(avail.y));

  controller_.renderToViewport(model, viewport, vpW, vpH, activeTool, collisionSegments, svgLookup,
                               overrideScene);

  const ImVec2 imgMin = ImGui::GetCursorScreenPos();
  const ImVec2 imgSize(static_cast<float>(vpW), static_cast<float>(vpH));
  ImTextureID texId = 0;
  if (callbacks.uploadViewportTexture) {
    texId = callbacks.uploadViewportTexture(viewport.colorBuffer());
  }
  if (texId != 0) {
    ImGui::Image(texId, imgSize);
  } else {
    ImGui::InvisibleButton("##scene_canvas", imgSize);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(imgMin, ImVec2(imgMin.x + imgSize.x, imgMin.y + imgSize.y),
                      IM_COL32(28, 34, 46, 255));
  }

  const bool hovered = ImGui::IsItemHovered();
  const ImGuiIO& io = ImGui::GetIO();
  if (hovered) {
    if (io.MouseWheel != 0.0f) {
      controller_.camera().zoom(static_cast<double>(io.MouseWheel));
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
      controller_.camera().orbit(-static_cast<double>(io.MouseDelta.x) * 0.008,
                                 static_cast<double>(io.MouseDelta.y) * 0.008);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
      controller_.camera().pan(static_cast<double>(io.MouseDelta.x),
                               static_cast<double>(io.MouseDelta.y), static_cast<double>(vpH));
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const double localX = static_cast<double>(io.MousePos.x - imgMin.x);
      const double localY = static_cast<double>(io.MousePos.y - imgMin.y);
      if (activeTool == EditorToolMode::TilePaint && callbacks.onTileClick) {
        const Ray3d ray = controller_.camera().screenToWorldRay(localX, localY, vpW, vpH);
        if (const auto hit = ray.intersectPlaneY(0.0)) {
          const Vector3d p = ray.at(*hit);
          const double cs = std::max(0.1, model.scene().tileGrid.cellSize);
          callbacks.onTileClick(TileCoord{static_cast<int32_t>(std::round(p.x / cs)), 0,
                                          static_cast<int32_t>(std::round(p.z / cs))},
                                io.KeyShift);
        }
      } else {
        (void)controller_.clickPick(model, viewport, localX, localY, io.KeyCtrl);
      }
    }
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && callbacks.onOpenSvgAsset) {
      if (const auto selId = model.primarySelection()) {
        if (const EditorSceneEntity* ent = model.scene().find(*selId)) {
          const auto svgIt = ent->components.find("SvgSprite");
          if (svgIt != ent->components.end()) {
            const auto pathIt = svgIt->second.find("asset");
            if (pathIt != svgIt->second.end() && pathIt->second.isString()) {
              callbacks.onOpenSvgAsset(*pathIt->second.asString());
            }
          }
        }
      }
    }
  }

  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kAssetDragPayloadType)) {
      if (payload->Data != nullptr && payload->DataSize > 0) {
        std::string dropped(static_cast<const char*>(payload->Data),
                            static_cast<size_t>(payload->DataSize));
        while (!dropped.empty() && dropped.back() == '\0') {
          dropped.pop_back();
        }
        const double localX = static_cast<double>(io.MousePos.x - imgMin.x);
        const double localY = static_cast<double>(io.MousePos.y - imgMin.y);
        (void)controller_.handleAssetDrop(model, dropped, localX, localY, vpW, vpH);
      }
    }
    ImGui::EndDragDropTarget();
  }

  ImGui::End();
}

}  // namespace donner::engine
