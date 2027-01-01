#include "donner/editor/PreviewCursor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <sstream>
#include <utility>

#include "donner/base/Box.h"
#include "donner/base/FormatNumber.h"
#include "donner/base/encoding/Base64.h"
#include "donner/svg/renderer/RendererImageIO.h"

namespace donner::editor {
namespace {

std::optional<Vector2i> SizeInCssPixels(const svg::ResolvedCursorImage& image) {
  // INVARIANT: The author chooses the scale, and it can be very small. Compare before the
  // conversion to an integer, or the size overflows.
  const double width = image.pixels.width / image.scale;
  const double height = image.pixels.height / image.scale;
  constexpr double kMaximum = svg::CursorLoader::kMaximumCursorImageDimension;
  if (!(width <= kMaximum && height <= kMaximum)) {
    return std::nullopt;
  }
  return Vector2i(std::max(1, static_cast<int>(std::lround(width))),
                  std::max(1, static_cast<int>(std::lround(height))));
}

/// Average the pixels of \p image inside \p area, and write the result to \p destination.
void AveragePixels(const svg::ImageResource& image, const Box2d& area, unsigned char* destination) {
  const int endX = std::min(image.width, static_cast<int>(std::ceil(area.bottomRight.x)));
  const int endY = std::min(image.height, static_cast<int>(std::ceil(area.bottomRight.y)));
  std::array<double, 3> color = {};
  double alpha = 0.0;
  for (int y = static_cast<int>(area.topLeft.y); y < endY; ++y) {
    const double coveredY =
        std::min(y + 1.0, area.bottomRight.y) - std::max(y + 0.0, area.topLeft.y);
    for (int x = static_cast<int>(area.topLeft.x); x < endX; ++x) {
      const double coveredX =
          std::min(x + 1.0, area.bottomRight.x) - std::max(x + 0.0, area.topLeft.x);
      const std::uint8_t* const source =
          image.data.data() + (static_cast<std::size_t>(y) * image.width + x) * 4u;
      const double weight = coveredX * coveredY * source[3];
      alpha += weight;
      for (std::size_t channel = 0; channel < color.size(); ++channel) {
        color[channel] += weight * source[channel];
      }
    }
  }
  if (alpha <= 0.0) {
    return;
  }
  for (std::size_t channel = 0; channel < color.size(); ++channel) {
    destination[channel] = static_cast<unsigned char>(std::lround(color[channel] / alpha));
  }
  destination[3] = static_cast<unsigned char>(std::lround(alpha / (area.width() * area.height())));
}

}  // namespace

bool PreviewCursor::update(const svg::SVGDocument& document, const Query& query,
                           DocumentCursorHost& host) {
  bool changed = false;
  if (query_ != query) {
    svg::DonnerController controller(document);
    std::optional<svg::Cursor> cursor = controller.cursorAt(query.documentPoint);
    // INVARIANT: Load images only for another cursor. Each move of the pointer over the same
    // element, and each frame of an animation, gets here.
    if (!query_ || cursor != cursor_ || query_->deviceScaleFactor != query.deviceScaleFactor) {
      svg::CursorLoaderOptions options;
      options.deviceScaleFactor = query.deviceScaleFactor;
      resolved_ = controller.resolveCursorAt(query.documentPoint, std::move(options))
                      .value_or(svg::ResolvedCursor());
      cursor_ = std::move(cursor);
      changed = true;
    }
    query_ = query;
  }
  return (!changed && host.showsDocumentCursor()) || host.showDocumentCursor(resolved_);
}

std::optional<DocumentCursorImage> ScaleDocumentCursorImage(const svg::ResolvedCursorImage& image) {
  const std::optional<Vector2i> size = SizeInCssPixels(image);
  if (!size) {
    return std::nullopt;
  }
  // SPEC: CSS Basic User Interface 4, section 5.1.1: a hot spot outside the image is clamped to it.
  // Its numbers count CSS pixels, because the resolution of an image sets its natural size.
  DocumentCursorImage result{
      .width = size->x,
      .height = size->y,
      .hotspotX = static_cast<int>(std::clamp(image.hotspot.x, 0.0, size->x - 1.0)),
      .hotspotY = static_cast<int>(std::clamp(image.hotspot.y, 0.0, size->y - 1.0)),
      .rgba = std::vector<unsigned char>(static_cast<std::size_t>(size->x) * size->y * 4u),
  };
  const Vector2d step(static_cast<double>(image.pixels.width) / size->x,
                      static_cast<double>(image.pixels.height) / size->y);
  for (int y = 0; y < size->y; ++y) {
    for (int x = 0; x < size->x; ++x) {
      AveragePixels(image.pixels, Box2d::FromXYWH(x * step.x, y * step.y, step.x, step.y),
                    result.rgba.data() + (static_cast<std::size_t>(y) * size->x + x) * 4u);
    }
  }
  return result;
}

std::string DocumentCursorCss(const svg::ResolvedCursor& cursor) {
  std::ostringstream css;
  if (cursor.image && SizeInCssPixels(*cursor.image)) {
    const svg::ResolvedCursorImage& image = *cursor.image;
    const std::string url = "url(\"data:image/png;base64," +
                            EncodeBase64Data(svg::RendererImageIO::writeRgbaPixelsToPngMemory(
                                image.pixels.data, image.pixels.width, image.pixels.height)) +
                            "\")";
    if (image.scale == 1.0) {
      css << url;
    } else {
      css << "image-set(" << url << " " << detail::FormatNumberForSVG(image.scale) << "x)";
    }
    css << " " << detail::FormatNumberForSVG(image.hotspot.x) << " "
        << detail::FormatNumberForSVG(image.hotspot.y) << ", ";
  }
  css << cursor.fallback;
  return css.str();
}

}  // namespace donner::editor
