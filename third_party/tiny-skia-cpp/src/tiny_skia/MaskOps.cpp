// Port of Mask::fill_path and Mask::intersect_path from mask.rs.
// Lives in the painter target to avoid a circular dependency between
// tiny_skia_core and tiny_skia_scan.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "tiny_skia/Color.h"
#include "tiny_skia/Mask.h"
#include "tiny_skia/Math.h"
#include "tiny_skia/Painter.h"
#include "tiny_skia/Path.h"
#include "tiny_skia/Pixmap.h"
#include "tiny_skia/pipeline/Blitter.h"
#include "tiny_skia/scan/Path.h"
#include "tiny_skia/scan/PathAa.h"

namespace tiny_skia {

namespace {

struct MaskPixelBounds {
  std::uint32_t left = 0;
  std::uint32_t top = 0;
  std::uint32_t right = 0;
  std::uint32_t bottom = 0;
};

MaskPixelBounds ComputeFillBounds(const Path& path, const ScreenIntRect& clipRect,
                                  std::uint32_t regionWidth, std::uint32_t regionHeight) {
  const std::uint32_t clipLeft = std::min(clipRect.left(), regionWidth);
  const std::uint32_t clipTop = std::min(clipRect.top(), regionHeight);
  const std::uint32_t clipRight = std::min(clipRect.right(), regionWidth);
  const std::uint32_t clipBottom = std::min(clipRect.bottom(), regionHeight);
  MaskPixelBounds result{clipLeft, clipTop, clipRight, clipBottom};

  const std::optional<Rect> finiteBounds = path.finiteBounds();
  if (!finiteBounds.has_value()) {
    return result;
  }
  constexpr float kMaxExactCropCoord = 0x1p24f;
  if (finiteBounds->left() < -kMaxExactCropCoord || finiteBounds->right() > kMaxExactCropCoord ||
      finiteBounds->top() < -kMaxExactCropCoord || finiteBounds->bottom() > kMaxExactCropCoord) {
    return result;
  }

  // Outset by 1 px so antialiased edge coverage and float rounding stay inside the crop.
  const double minX = std::floor(static_cast<double>(finiteBounds->left())) - 1.0;
  const double minY = std::floor(static_cast<double>(finiteBounds->top())) - 1.0;
  const double maxX = std::ceil(static_cast<double>(finiteBounds->right())) + 1.0;
  const double maxY = std::ceil(static_cast<double>(finiteBounds->bottom())) + 1.0;

  result.left = static_cast<std::uint32_t>(
      std::clamp(minX, static_cast<double>(clipLeft), static_cast<double>(clipRight)));
  result.top = static_cast<std::uint32_t>(
      std::clamp(minY, static_cast<double>(clipTop), static_cast<double>(clipBottom)));
  result.right = static_cast<std::uint32_t>(
      std::clamp(maxX, static_cast<double>(clipLeft), static_cast<double>(clipRight)));
  result.bottom = static_cast<std::uint32_t>(
      std::clamp(maxY, static_cast<double>(clipTop), static_cast<double>(clipBottom)));
  return result;
}

void ClearMaskRows(std::uint8_t* maskData, std::size_t maskStride, std::uint32_t startY,
                   std::uint32_t endY, std::uint32_t width) {
  for (std::uint32_t y = startY; y < endY; ++y) {
    std::fill_n(maskData + static_cast<std::size_t>(y) * maskStride, width, std::uint8_t{0});
  }
}

// Fill into a temporary RGBA pixmap cropped to the path bounds and extract alpha back to mask
// data. The RasterPipelineBlitter operates on RGBA (4 bytes per pixel), while Mask stores 1 byte
// per pixel.
void fillMaskRegion(const Path& path, FillRule fillRule, bool antiAlias,
                    const ScreenIntRect& clipRect, std::uint8_t* maskData, std::size_t maskStride,
                    std::uint32_t regionWidth, std::uint32_t regionHeight,
                    LinearPathBudget* polygonBudget) {
  const MaskPixelBounds bounds = ComputeFillBounds(path, clipRect, regionWidth, regionHeight);
  if (bounds.left >= bounds.right || bounds.top >= bounds.bottom) {
    // Preserve full-region overwrite semantics even when the caller reuses a non-zero mask.
    ClearMaskRows(maskData, maskStride, 0, regionHeight, regionWidth);
    return;
  }

  std::uint32_t cropLeft = bounds.left;
  std::uint32_t cropTop = bounds.top;
  std::uint32_t cropRight = bounds.right;
  std::uint32_t cropBottom = bounds.bottom;
  const bool needsCrop =
      cropLeft > 0 || cropTop > 0 || cropRight < regionWidth || cropBottom < regionHeight;

  std::optional<Path> shiftedPath;
  const Path* activePath = &path;
  ScreenIntRect activeClip = clipRect;
  if (needsCrop) {
    const Transform shift =
        Transform::fromTranslate(-static_cast<float>(cropLeft), -static_cast<float>(cropTop));
    shiftedPath = path.transform(shift);
    const auto maybeClip =
        ScreenIntRect::fromXYWH(0, 0, cropRight - cropLeft, cropBottom - cropTop);
    if (shiftedPath.has_value() && maybeClip.has_value()) {
      activePath = &*shiftedPath;
      activeClip = *maybeClip;
    } else {
      cropLeft = 0;
      cropTop = 0;
      cropRight = regionWidth;
      cropBottom = regionHeight;
    }
  }

  const std::uint32_t tempWidth = cropRight - cropLeft;
  const std::uint32_t tempHeight = cropBottom - cropTop;
  auto tempPixmap = Pixmap::fromSize(tempWidth, tempHeight);
  if (!tempPixmap) {
    return;
  }
  auto tempMut = tempPixmap->mutableView();
  auto subpix = tempMut.subpixmap();

  auto blitter = pipeline::RasterPipelineBlitter::createMask(&subpix);
  if (!blitter.has_value()) {
    return;
  }

  if (antiAlias) {
    scan::path_aa::fillPath(*activePath, fillRule, activeClip, *blitter, nullptr, false,
                            polygonBudget);
  } else {
    scan::fillPath(*activePath, fillRule, activeClip, *blitter);
  }

  ClearMaskRows(maskData, maskStride, 0, cropTop, regionWidth);
  const auto* rgba = tempPixmap->data().data();
  for (std::uint32_t y = 0; y < tempHeight; ++y) {
    std::uint8_t* dstRow = maskData + static_cast<std::size_t>(cropTop + y) * maskStride;
    if (cropLeft > 0) {
      std::fill_n(dstRow, cropLeft, std::uint8_t{0});
    }
    const auto* srcRow = rgba + static_cast<std::size_t>(y) * tempWidth * 4u;
    for (std::uint32_t x = 0; x < tempWidth; ++x) {
      dstRow[cropLeft + x] = srcRow[static_cast<std::size_t>(x) * 4u + 3u];
    }
    if (cropRight < regionWidth) {
      std::fill_n(dstRow + cropRight, regionWidth - cropRight, std::uint8_t{0});
    }
  }
  ClearMaskRows(maskData, maskStride, cropBottom, regionHeight, regionWidth);
}

}  // namespace

void Mask::fillPath(const Path& path, FillRule fillRule, bool antiAlias, Transform transform,
                    LinearPathBudget* polygonBudget) {
  if (transform.isIdentity()) {
    detail::recordPathIfLost(polygonBudget, path, transform, size_, detail::PathDraw::Fill);

    // Skip empty paths and horizontal/vertical lines.
    const auto pathBounds = path.bounds();
    if (isNearlyZero(pathBounds.width()) || isNearlyZero(pathBounds.height())) {
      return;
    }

    if (detail::isTooBigForMath(path)) {
      return;
    }

    if (auto tiler = detail::DrawTiler::create(width(), height())) {
      auto pathCopy = path;

      while (auto tile = tiler->next()) {
        const auto ts = Transform::fromTranslate(-static_cast<float>(tile->x()),
                                                 -static_cast<float>(tile->y()));
        auto transformed = pathCopy.transform(ts);
        if (!transformed.has_value()) {
          return;
        }
        pathCopy = std::move(*transformed);

        const auto clipRect = tile->size().toScreenIntRect(0, 0);
        auto subpix = subpixmap(tile->toIntRect());
        if (!subpix.has_value()) {
          continue;
        }

        fillMaskRegion(pathCopy, fillRule, antiAlias, clipRect, subpix->data, subpix->realWidth,
                       subpix->size.width(), subpix->size.height(), polygonBudget);

        const auto tsBack =
            Transform::fromTranslate(static_cast<float>(tile->x()), static_cast<float>(tile->y()));
        auto untransformed = pathCopy.transform(tsBack);
        if (!untransformed.has_value()) {
          return;
        }
        pathCopy = std::move(*untransformed);
      }
    } else {
      const auto clipRect = size_.toScreenIntRect(0, 0);
      fillMaskRegion(path, fillRule, antiAlias, clipRect, data_.data(), width(), width(), height(),
                     polygonBudget);
    }
  } else {
    auto transformed = path.transform(transform);
    if (!transformed.has_value()) {
      detail::recordPathIfLost(polygonBudget, path, transform, size_, detail::PathDraw::Fill);
      return;
    }
    fillPath(*transformed, fillRule, antiAlias, Transform::identity(), polygonBudget);
  }
}

void Mask::intersectPath(const Path& path, FillRule fillRule, bool antiAlias, Transform transform,
                         LinearPathBudget* polygonBudget) {
  auto submask = Mask::fromSize(width(), height());
  if (!submask.has_value()) {
    return;
  }
  submask->fillPath(path, fillRule, antiAlias, transform, polygonBudget);

  for (std::size_t i = 0; i < data_.size(); ++i) {
    data_[i] = premultiplyU8(data_[i], submask->data_[i]);
  }
}

}  // namespace tiny_skia
