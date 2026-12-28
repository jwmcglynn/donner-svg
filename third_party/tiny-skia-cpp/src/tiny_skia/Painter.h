#pragma once

/// @file Painter.h
/// @brief Static drawing operations for rendering onto pixmaps.

#include <cstdint>
#include <optional>
#include <vector>

#include "tiny_skia/Blitter.h"
#include "tiny_skia/Geom.h"
#include "tiny_skia/LinearPathBudget.h"
#include "tiny_skia/Mask.h"
#include "tiny_skia/Paint.h"
#include "tiny_skia/Path.h"
#include "tiny_skia/Pixmap.h"
#include "tiny_skia/Stroke.h"

namespace tiny_skia {

/// @internal
namespace detail {

/// @internal
/// Splits the target pixmap into a list of tiles for large pixmaps.
class DrawTiler {
 public:
  static constexpr std::uint32_t kMaxDimensions = 8192 - 1;

  /// Returns true if tiling is required for the given dimensions.
  [[nodiscard]] static bool required(std::uint32_t imageWidth, std::uint32_t imageHeight) {
    return imageWidth > kMaxDimensions || imageHeight > kMaxDimensions;
  }

  /// Creates a tiler if tiling is required, otherwise returns nullopt.
  [[nodiscard]] static std::optional<DrawTiler> create(std::uint32_t imageWidth,
                                                       std::uint32_t imageHeight) {
    if (required(imageWidth, imageHeight)) {
      return DrawTiler(imageWidth, imageHeight);
    }
    return std::nullopt;
  }

  /// Returns the next tile, or nullopt when iteration is complete.
  [[nodiscard]] std::optional<ScreenIntRect> next() {
    if (finished_) {
      return std::nullopt;
    }

    if (xOffset_ < imageWidth_ && yOffset_ < imageHeight_) {
      const auto h = (yOffset_ < imageHeight_)
                         ? std::min(imageHeight_ - yOffset_, kMaxDimensions)
                         : imageHeight_;

      const auto r = ScreenIntRect::fromXYWH(xOffset_, yOffset_,
                                             std::min(imageWidth_ - xOffset_, kMaxDimensions), h);

      xOffset_ += kMaxDimensions;
      if (xOffset_ >= imageWidth_) {
        xOffset_ = 0;
        yOffset_ += kMaxDimensions;
      }

      return r;
    }

    return std::nullopt;
  }

 private:
  explicit DrawTiler(std::uint32_t imageWidth, std::uint32_t imageHeight)
      : imageWidth_(imageWidth), imageHeight_(imageHeight) {}

  std::uint32_t imageWidth_ = 0;
  std::uint32_t imageHeight_ = 0;
  std::uint32_t xOffset_ = 0;
  std::uint32_t yOffset_ = 0;
  bool finished_ = false;
};

/// @internal
/// Returns true if the path's bounds are too large for fixed-point math.
[[nodiscard]] bool isTooBigForMath(const Path& path);

/// @internal
/// How a path is drawn, for \ref recordPathIfLost.
enum class PathDraw : std::uint8_t {
  Fill,      ///< The area inside the path.
  Hairline,  ///< A line of at most one pixel along the path.
};

/// @internal
/// Donner addition: counts \p path in \p budget if it covers part of a destination of \p size, but
/// the scan converters draw nothing of it. That happens when, after \p transform, its coordinates
/// are not finite, are too large for the curve math, or span more pixels than fit in 32-bit
/// integers. A path without an area to fill, or outside the destination, loses nothing. A
/// coordinate that is not a number counts as lost, because it has no position. Does nothing
/// without a budget.
void recordPathIfLost(LinearPathBudget* budget, const Path& path, const Transform& transform,
                      IntSize size, PathDraw draw);

/// @internal
/// Donner addition: counts \p path in \p budget if a pixel of a destination of \p size shows it,
/// but \p paint has a shader whose transform cannot be inverted, so nothing is drawn. Both are in
/// the space of the destination. A paint that keeps the destination as it is loses nothing, and
/// neither does one that is mapped to a line or a point. Does nothing without a budget.
/// @param hairlineCoverage Result of \ref treatAsHairline if a hairline is drawn along the path, or
///   `std::nullopt` if the path is filled.
void recordPathIfShaderIsLost(LinearPathBudget* budget, const Path& path, const Paint& paint,
                              IntSize size, std::optional<float> hairlineCoverage = std::nullopt);

/// @internal
/// Donner addition: counts \p path in \p budget if its stroke can reach a destination of \p size,
/// but the coordinates before \p transform are not finite or too large to compute the outline. The
/// stroker leaves out such a part without a trace, or returns no outline. Does nothing without a
/// budget.
void recordStrokeIfLost(LinearPathBudget* budget, const Path& path, const Stroke& stroke,
                        const Transform& transform, IntSize size);

/// @internal
/// Determines if a stroke should be treated as a hairline.
[[nodiscard]] std::optional<float> treatAsHairline(const Paint& paint, float strokeWidth,
                                                   Transform ts);

}  // namespace detail

/// @internal
/// Internal rendering implementation. Use the drawing methods on
/// Pixmap or MutablePixmapView instead.
class Painter {
 public:
  Painter() = delete;

  /// Fills an axis-aligned rectangle.
  ///
  /// @param wrapper Optional interception point for the blitter the scan converter is driven
  ///   with. Passing nullptr draws exactly as if the parameter did not exist.
  static void fillRect(MutablePixmapView& pixmap, const Rect& rect, const Paint& paint,
                       Transform transform = Transform::identity(), const Mask* mask = nullptr,
                       BlitterWrapper* wrapper = nullptr);

  /// Fills a path using the given fill rule.
  ///
  /// @param wrapper See fillRect.
  /// @param deviceAaClip Optional fractional rectangular clip in surface pixels when antialiasing.
  ///   The rectangle intersects the path before scan conversion. An ordinary coverage mask, if
  ///   supplied, still applies to the resulting coverage.
  static void fillPath(MutablePixmapView& pixmap, const Path& path, const Paint& paint,
                       FillRule fillRule, Transform transform = Transform::identity(),
                       const Mask* mask = nullptr, BlitterWrapper* wrapper = nullptr,
                       const Rect* deviceAaClip = nullptr);

  /// Fill a group of already expanded stroke contours together. Keeps the sampling grid
  /// of strokePath, including when the outline spans several independent glyphs.
  static void fillStrokeOutline(MutablePixmapView& pixmap, const Path& outline,
                                const Paint& paint, Transform transform, const Mask* mask);

  /// Composites a source pixmap onto a destination at offset (x, y).
  static void drawPixmap(MutablePixmapView& pixmap, std::int32_t x, std::int32_t y, PixmapView src,
                         const PixmapPaint& paint = {}, Transform transform = Transform::identity(),
                         const Mask* mask = nullptr);

  /// Applies a mask to already-drawn content.
  static void applyMask(MutablePixmapView& pixmap, const Mask& mask);

  /// Strokes a path with the given stroke settings.
  ///
  /// @param wrapper See fillRect.
  /// @param limits Optional bounds on the stroke's dash measurement and expanded outline (a Donner
  ///   addition; see StrokeLimits). A stroke past either draws nothing and sets
  ///   `limits->exceeded`.
  static void strokePath(MutablePixmapView& pixmap, const Path& path, const Paint& paint,
                         const Stroke& stroke, Transform transform = Transform::identity(),
                         const Mask* mask = nullptr, BlitterWrapper* wrapper = nullptr,
                         StrokeLimits* limits = nullptr);

 private:
  /// @internal
  static void strokeHairline(const Path& path, const Paint& paint, LineCap lineCap,
                             std::optional<SubMaskView> mask, MutableSubPixmapView& subpix,
                             BlitterWrapper* wrapper);
};

}  // namespace tiny_skia
