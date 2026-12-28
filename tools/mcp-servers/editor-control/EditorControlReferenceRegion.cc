#include "tools/mcp-servers/editor-control/EditorControlReferenceRegion.h"

#include <algorithm>
#include <cmath>

#include "donner/base/MathUtils.h"

namespace donner::editor::mcp {

namespace {

/// Distance from a pixel edge, in pixels, that counts as lying on that edge. Without it, rounding
/// error in the transform would add a pixel to a region that ends exactly on an edge.
constexpr double kPixelEdgeTolerance = 1e-6;

bool IsWithinMagnitude(double value) {
  return std::isfinite(value) && std::abs(value) <= kMaxDocumentRectMagnitude;
}

bool IsUsableRasterScale(double scale) {
  return std::isfinite(scale) && scale >= 1.0 / kMaxRasterScale && scale <= kMaxRasterScale;
}

int FloorToPixel(double position, int rasterExtent) {
  return static_cast<int>(std::clamp(std::floor(position + kPixelEdgeTolerance), 0.0,
                                     static_cast<double>(rasterExtent)));
}

int CeilToPixel(double position, int rasterExtent) {
  return static_cast<int>(std::clamp(std::ceil(position - kPixelEdgeTolerance), 0.0,
                                     static_cast<double>(rasterExtent)));
}

}  // namespace

bool IsUsableDocumentRect(const Box2d& rect) {
  return IsWithinMagnitude(rect.topLeft.x) && IsWithinMagnitude(rect.topLeft.y) &&
         IsWithinMagnitude(rect.width()) && IsWithinMagnitude(rect.height()) &&
         rect.width() > 0.0 && rect.height() > 0.0;
}

bool IsScaleAndTranslation(const Transform2d& transform) {
  return std::ranges::all_of(transform.data, [](double value) { return std::isfinite(value); }) &&
         NearZero(transform.data[1]) && NearZero(transform.data[2]) &&
         !NearZero(transform.data[0]) && !NearZero(transform.data[3]);
}

std::optional<Transform2d> RasterFromDocumentRect(const Box2d& documentRect,
                                                  const Vector2i& rasterSize) {
  if (!IsUsableDocumentRect(documentRect) || rasterSize.x <= 0 || rasterSize.y <= 0) {
    return std::nullopt;
  }
  const Vector2d scale(rasterSize.x / documentRect.width(), rasterSize.y / documentRect.height());
  if (!IsUsableRasterScale(scale.x) || !IsUsableRasterScale(scale.y)) {
    return std::nullopt;
  }
  return Transform2d::Translate(-documentRect.topLeft) * Transform2d::Scale(scale);
}

std::optional<PixelRect> PixelsCoveringRegion(const Box2d& documentRegion,
                                              const Transform2d& rasterFromDocument,
                                              const Vector2i& rasterSize) {
  const Box2d rasterRegion = rasterFromDocument.transformBox(documentRegion);
  const Vector2i begin(FloorToPixel(rasterRegion.topLeft.x, rasterSize.x),
                       FloorToPixel(rasterRegion.topLeft.y, rasterSize.y));
  const Vector2i end(CeilToPixel(rasterRegion.bottomRight.x, rasterSize.x),
                     CeilToPixel(rasterRegion.bottomRight.y, rasterSize.y));
  if (begin.x >= end.x || begin.y >= end.y) {
    return std::nullopt;
  }
  return PixelRect{.origin = begin, .size = end - begin};
}

Box2d DocumentBoundsOfPixels(const PixelRect& pixels, const Transform2d& rasterFromDocument) {
  return rasterFromDocument.inverse().transformBox(
      Box2d(Vector2d(pixels.origin), Vector2d(pixels.origin + pixels.size)));
}

}  // namespace donner::editor::mcp
