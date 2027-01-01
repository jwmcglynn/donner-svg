#include "donner/svg/text/ColrGlyph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/base/PathClip.h"

namespace donner::svg {
namespace {

constexpr std::size_t kMaximumColrLayers = 1024;
constexpr std::size_t kMaximumColrV1Depth = 16;
constexpr std::size_t kMaximumColrV1Visits = 4096;
constexpr std::size_t kMaximumColorStops = 4096;  ///< Limit for all gradients of a glyph.
constexpr std::uint16_t kForegroundPaletteIndex = 0xFFFFu;

std::optional<std::size_t> CheckedAdd(std::size_t lhs, std::size_t rhs) {
  return rhs <= std::numeric_limits<std::size_t>::max() - lhs ? std::optional(lhs + rhs)
                                                              : std::nullopt;
}

std::optional<std::size_t> CheckedMul(std::size_t lhs, std::size_t rhs) {
  return lhs == 0u || rhs <= std::numeric_limits<std::size_t>::max() / lhs
             ? std::optional(lhs * rhs)
             : std::nullopt;
}

bool IsFiniteTransform(const Transform2d& destFromSource) {
  for (const double value : destFromSource.data) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

class Reader {
public:
  explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  std::optional<std::uint8_t> u8(std::size_t offset) const {
    return offset < bytes_.size() ? std::optional(bytes_[offset]) : std::nullopt;
  }

  std::optional<std::uint16_t> u16(std::size_t offset) const {
    if (offset > bytes_.size() || bytes_.size() - offset < 2u) {
      return std::nullopt;
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes_[offset]) << 8) |
                                      bytes_[offset + 1u]);
  }

  std::optional<std::int16_t> i16(std::size_t offset) const {
    const auto value = u16(offset);
    return value ? std::optional(static_cast<std::int16_t>(*value)) : std::nullopt;
  }

  std::optional<std::uint32_t> u24(std::size_t offset) const {
    if (offset > bytes_.size() || bytes_.size() - offset < 3u) {
      return std::nullopt;
    }
    return (static_cast<std::uint32_t>(bytes_[offset]) << 16) |
           (static_cast<std::uint32_t>(bytes_[offset + 1u]) << 8) |
           static_cast<std::uint32_t>(bytes_[offset + 2u]);
  }

  std::optional<std::uint32_t> u32(std::size_t offset) const {
    if (offset > bytes_.size() || bytes_.size() - offset < 4u) {
      return std::nullopt;
    }
    const auto high = u16(offset);
    const auto low = u16(offset + 2u);
    return high && low ? std::optional((static_cast<std::uint32_t>(*high) << 16) | *low)
                       : std::nullopt;
  }

  std::optional<std::int32_t> i32(std::size_t offset) const {
    const auto value = u32(offset);
    return value ? std::optional(static_cast<std::int32_t>(*value)) : std::nullopt;
  }

  std::optional<double> f2dot14(std::size_t offset) const {
    const auto raw = i16(offset);
    return raw ? std::optional(static_cast<double>(*raw) / 16384.0) : std::nullopt;
  }

  std::optional<double> fixed16dot16(std::size_t offset) const {
    const auto raw = i32(offset);
    return raw ? std::optional(static_cast<double>(*raw) / 65536.0) : std::nullopt;
  }

  std::size_t size() const { return bytes_.size(); }

private:
  std::span<const std::uint8_t> bytes_;
};

struct CpalPalette {
  std::span<const std::uint8_t> table;
  std::uint16_t numPaletteEntries = 0;
  std::uint32_t colorRecordsOffset = 0;
  std::uint16_t palette0Start = 0;

  std::optional<css::RGBA> colorAt(std::uint16_t paletteIndex, double alphaScale = 1.0) const {
    if (paletteIndex >= numPaletteEntries) {
      return std::nullopt;
    }
    const auto recordIndex =
        CheckedAdd(static_cast<std::size_t>(palette0Start), static_cast<std::size_t>(paletteIndex));
    const auto recordBytes = recordIndex ? CheckedMul(*recordIndex, 4u) : std::nullopt;
    const auto byteOffset =
        recordBytes ? CheckedAdd(static_cast<std::size_t>(colorRecordsOffset), *recordBytes)
                    : std::nullopt;
    if (!byteOffset || *byteOffset > table.size() || table.size() - *byteOffset < 4u) {
      return std::nullopt;
    }
    // SPEC: OpenType, CPAL table, Palette entries and color records: the order of a color record is
    // BGRA.
    const std::uint8_t b = table[*byteOffset];
    const std::uint8_t g = table[*byteOffset + 1u];
    const std::uint8_t r = table[*byteOffset + 2u];
    const std::uint8_t a = table[*byteOffset + 3u];
    const double scaledAlpha =
        std::clamp(static_cast<double>(a) * std::clamp(alphaScale, 0.0, 1.0), 0.0, 255.0);
    return css::RGBA(r, g, b, static_cast<std::uint8_t>(std::lround(scaledAlpha)));
  }
};

bool ValidCpalBounds(std::size_t tableSize, std::uint16_t numEntries, std::uint16_t numPalettes,
                     std::uint16_t numRecords, std::uint32_t recordsOffset,
                     std::uint16_t palette0Start) {
  const auto endIndex =
      CheckedAdd(static_cast<std::size_t>(palette0Start), static_cast<std::size_t>(numEntries));
  const auto recordsBytes = CheckedMul(static_cast<std::size_t>(numRecords), 4u);
  return numEntries > 0u && numPalettes > 0u && endIndex && *endIndex <= numRecords &&
         recordsBytes && recordsOffset <= tableSize && *recordsBytes <= tableSize - recordsOffset;
}

std::optional<CpalPalette> ReadCpalPalette0(std::span<const std::uint8_t> cpalBytes) {
  if (cpalBytes.size() < 14u) {
    return std::nullopt;
  }
  const Reader r(cpalBytes);
  const std::uint16_t version = *r.u16(0);
  const std::uint16_t numEntries = *r.u16(2);
  const std::uint16_t numPalettes = *r.u16(4);
  const std::uint16_t numRecords = *r.u16(6);
  const std::uint32_t recordsOffset = *r.u32(8);
  const std::uint16_t palette0Start = *r.u16(12);
  if (version > 1u || !ValidCpalBounds(cpalBytes.size(), numEntries, numPalettes, numRecords,
                                       recordsOffset, palette0Start)) {
    return std::nullopt;
  }
  return CpalPalette{cpalBytes, numEntries, recordsOffset, palette0Start};
}

std::optional<std::size_t> BinarySearchGlyphRecord(const Reader& colr, std::size_t tableOffset,
                                                   std::size_t count, std::size_t stride,
                                                   std::uint16_t glyphId) {
  std::size_t lo = 0;
  std::size_t hi = count;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2u;
    const auto scaled = CheckedMul(mid, stride);
    const auto entryOff = scaled ? CheckedAdd(tableOffset, *scaled) : std::nullopt;
    const auto midGlyph = entryOff ? colr.u16(*entryOff) : std::nullopt;
    if (!midGlyph) {
      return std::nullopt;
    }
    if (*midGlyph == glyphId) {
      return mid;
    }
    if (*midGlyph < glyphId) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  return std::nullopt;
}

std::optional<std::vector<ColrGlyphLayer>> ReadColrV0Layers(
    const Reader& colr, const CpalPalette& cpal, std::size_t layerRecordsOffset,
    std::uint16_t firstLayer, std::uint16_t numLayers, std::uint16_t numGlyphs) {
  std::vector<ColrGlyphLayer> layers;
  layers.reserve(numLayers);
  for (std::uint16_t i = 0; i < numLayers; ++i) {
    const auto idx = CheckedAdd(static_cast<std::size_t>(firstLayer), i);
    const auto bytes = idx ? CheckedMul(*idx, 4u) : std::nullopt;
    const auto layerOffset = bytes ? CheckedAdd(layerRecordsOffset, *bytes) : std::nullopt;
    if (!layerOffset) {
      return std::nullopt;
    }
    const auto layerGlyph = colr.u16(*layerOffset);
    const auto paletteIndex = colr.u16(*layerOffset + 2u);
    if (!layerGlyph || !paletteIndex || *layerGlyph >= numGlyphs) {
      return std::nullopt;
    }
    std::optional<css::RGBA> color;
    if (*paletteIndex != kForegroundPaletteIndex) {
      color = cpal.colorAt(*paletteIndex);
      if (!color) {
        return std::nullopt;
      }
    }
    layers.push_back(ColrGlyphLayer{static_cast<int>(*layerGlyph), color, 1.0, Transform2d()});
  }
  return layers;
}

struct ColrV0Header {
  std::uint16_t numBase = 0;
  std::uint32_t baseOff = 0;
  std::uint32_t layerOff = 0;
  std::uint16_t numLayerRecords = 0;
};

std::optional<ColrV0Header> ReadColrV0Header(const Reader& colr) {
  if (colr.size() < 14u) {
    return std::nullopt;
  }
  const ColrV0Header hdr{*colr.u16(2), *colr.u32(4), *colr.u32(8), *colr.u16(12)};
  const bool baseOk = hdr.numBase > 0u && hdr.baseOff <= colr.size() &&
                      hdr.numBase <= (colr.size() - hdr.baseOff) / 6u;
  const bool layerOk =
      hdr.layerOff <= colr.size() && hdr.numLayerRecords <= (colr.size() - hdr.layerOff) / 4u;
  return baseOk && layerOk ? std::optional(hdr) : std::nullopt;
}

/// Returns the offset of the version 0 record of a glyph.
std::optional<std::size_t> FindColrV0Record(const Reader& colr, const ColrV0Header& hdr,
                                            std::uint16_t glyphId) {
  const auto found = BinarySearchGlyphRecord(colr, hdr.baseOff, hdr.numBase, 6u, glyphId);
  return found ? CheckedAdd(hdr.baseOff, *found * 6u) : std::nullopt;
}

std::optional<std::vector<ColrGlyphLayer>> QueryColrV0(const Reader& colr, const CpalPalette& cpal,
                                                       std::uint16_t glyphId,
                                                       std::uint16_t numGlyphs,
                                                       std::size_t& paintsRead) {
  const auto hdr = ReadColrV0Header(colr);
  const auto recOff = hdr ? FindColrV0Record(colr, *hdr, glyphId) : std::nullopt;
  if (!recOff) {
    return std::nullopt;
  }
  const auto firstLayer = colr.u16(*recOff + 2u);
  const auto numLayers = colr.u16(*recOff + 4u);
  if (!firstLayer || !numLayers || *numLayers == 0u || *numLayers > kMaximumColrLayers ||
      *firstLayer > hdr->numLayerRecords || *numLayers > hdr->numLayerRecords - *firstLayer) {
    return std::nullopt;
  }
  paintsRead += *numLayers;
  return ReadColrV0Layers(colr, cpal, hdr->layerOff, *firstLayer, *numLayers, numGlyphs);
}

/// Reads the clip boxes of a COLR v1 table.
class ClipListReader {
public:
  /// @param colr Whole `COLR` table.
  /// @param offset Offset of its `ClipList`, or zero if it has none.
  ClipListReader(const Reader& colr, std::size_t offset) : colr_(colr), offset_(offset) {}

  /// Find the clip box of a glyph.
  /// @param glyphId Glyph to look for.
  /// @param[out] box Box of the glyph, or `std::nullopt` if it has none.
  /// @return False if the list is malformed, or if the box varies with the font's axes.
  bool find(std::uint16_t glyphId, std::optional<Box2d>& box) const {
    box.reset();
    if (offset_ == 0u) {
      return true;
    }
    const auto format = colr_.u8(offset_);
    const auto count = colr_.u32(offset_ + 1u);
    if (format != 1u || !count || *count > (colr_.size() - offset_ - kHeaderSize) / kRecordSize) {
      return false;
    }

    // SPEC: The records are sorted by their first glyph, and their ranges do not overlap.
    std::size_t begin = 0;
    std::size_t end = *count;
    while (begin < end) {
      const std::size_t middle = begin + (end - begin) / 2u;
      const std::size_t record = offset_ + kHeaderSize + middle * kRecordSize;
      if (glyphId < *colr_.u16(record)) {
        end = middle;
      } else if (glyphId > *colr_.u16(record + 2u)) {
        begin = middle + 1u;
      } else {
        box = readBox(offset_ + *colr_.u24(record + 4u));
        return box.has_value();
      }
    }
    return true;
  }

private:
  static constexpr std::size_t kHeaderSize = 5;  ///< Format and number of records.
  static constexpr std::size_t kRecordSize = 7;  ///< First glyph, last glyph and offset of the box.

  /// Read a `ClipBox` of format 1. Format 2 needs the variation data, which is not read.
  std::optional<Box2d> readBox(std::size_t box) const {
    const auto format = colr_.u8(box);
    const auto xMin = colr_.i16(box + 1u);
    const auto yMin = colr_.i16(box + 3u);
    const auto xMax = colr_.i16(box + 5u);
    const auto yMax = colr_.i16(box + 7u);
    if (format != 1u || !xMin || !yMin || !xMax || !yMax || *xMin > *xMax || *yMin > *yMax) {
      return std::nullopt;
    }
    return Box2d(Vector2d(*xMin, *yMin), Vector2d(*xMax, *yMax));
  }

  const Reader& colr_;
  std::size_t offset_;
};

/// Color stops of a gradient in the order of their offsets, which are as in the font.
struct ColorLine {
  GradientSpreadMethod spreadMethod = GradientSpreadMethod::Pad;
  std::vector<GradientStop> stops;
};

/// Read one record of a `ColorLine`.
std::optional<GradientStop> ReadColorStop(const Reader& colr, const CpalPalette& cpal,
                                          std::size_t offset) {
  const auto stopOffset = colr.f2dot14(offset);
  const auto paletteIndex = colr.u16(offset + 2u);
  const auto alpha = colr.f2dot14(offset + 4u);
  if (!stopOffset || !paletteIndex || !alpha) {
    return std::nullopt;
  }
  GradientStop stop;
  stop.offset = NarrowToFloat(*stopOffset);
  if (*paletteIndex == kForegroundPaletteIndex) {
    stop.color = css::Color(css::Color::CurrentColor());
    stop.opacity = NarrowToFloat(std::clamp(*alpha, 0.0, 1.0));
    return stop;
  }
  const auto color = cpal.colorAt(*paletteIndex, *alpha);
  if (!color) {
    return std::nullopt;
  }
  stop.color = css::Color(*color);
  return stop;
}

/// Read a `ColorLine`, and add its stops to \p stopsRead, which is for all lines of a glyph.
std::optional<ColorLine> ReadColorLine(const Reader& colr, const CpalPalette& cpal,
                                       std::size_t offset, std::size_t& stopsRead) {
  const auto extend = colr.u8(offset);
  const auto count = colr.u16(offset + 1u);
  if (!extend || !count || *count > kMaximumColorStops - stopsRead) {
    return std::nullopt;
  }
  stopsRead += *count;
  ColorLine line;
  // SPEC: An unknown extend mode means pad.
  if (*extend == 1u) {
    line.spreadMethod = GradientSpreadMethod::Repeat;
  } else if (*extend == 2u) {
    line.spreadMethod = GradientSpreadMethod::Reflect;
  }
  for (std::size_t i = 0; i < *count; ++i) {
    const auto stop = ReadColorStop(colr, cpal, offset + 3u + i * 6u);
    if (!stop) {
      return std::nullopt;
    }
    line.stops.push_back(*stop);
  }
  // SPEC: Stops apply in the order of their offsets. Those with the same offset keep the order of
  // the font, because the first one counts below the offset and the last one from it on.
  std::ranges::stable_sort(line.stops, {}, &GradientStop::offset);
  return line;
}

/// Scale the offsets of a color line with at least two stops to the range from 0 to 1.
/// @param[in,out] line Color line to change.
/// @return The offsets in the font that became 0 and 1, or `std::nullopt` if the line paints
///   nothing.
std::optional<std::pair<double, double>> NormalizeColorLine(ColorLine& line) {
  const double first = line.stops.front().offset;
  const double last = line.stops.back().offset;
  if (first < last) {
    for (GradientStop& stop : line.stops) {
      stop.offset = NarrowToFloat((stop.offset - first) / (last - first));
    }
    return std::pair(first, last);
  }
  // SPEC: If all stops have one offset, the line has the color of the first one below it and the
  // color of the last one from it on. It paints nothing if it repeats or reflects.
  if (line.spreadMethod != GradientSpreadMethod::Pad) {
    return std::nullopt;
  }
  const double start = std::min(first, 0.0);
  const double end = std::max(first, 1.0);
  const float edge = NarrowToFloat((first - start) / (end - start));
  line.stops = {line.stops.front(), line.stops.front(), line.stops.back(), line.stops.back()};
  line.stops[0].offset = 0.0f;
  line.stops[1].offset = edge;
  line.stops[2].offset = edge;
  line.stops[3].offset = 1.0f;
  return std::pair(start, end);
}

/// Result of reading the paint of a layer.
enum class LayerPaintResult {
  Paint,        ///< The layer has a paint.
  Nothing,      ///< The font asks for a paint that paints nothing.
  Unsupported,  ///< The paint cannot be drawn as the font asks for it.
};

/// Set the geometry of a linear gradient.
/// @param points The points p0, p1 and p2 of `PaintLinearGradient`.
/// @param[in,out] line Color line with at least two stops.
/// @param[out] gradient Gradient to fill in, without its stops.
LayerPaintResult ResolveLinearGradient(const std::array<Vector2d, 3>& points, ColorLine& line,
                                       InlineGradient& gradient) {
  const Vector2d axis = points[1] - points[0];
  const Vector2d normal(points[2].y - points[0].y, points[0].x - points[2].x);
  const double projection = axis.dot(normal);
  // SPEC: Nothing is painted if p1 or p2 is p0, or if the lines to them are parallel. The numbers
  // are integers, so the product is exact.
  if (projection == 0.0) {
    return LayerPaintResult::Nothing;
  }
  const auto range = NormalizeColorLine(line);
  if (!range) {
    return LayerPaintResult::Nothing;
  }
  // SPEC: Colors run along the projection of the line from p0 to p1 on the normal of the line from
  // p0 to p2.
  const Vector2d projected = normal * (projection / normal.lengthSquared());
  gradient.type = InlineGradient::Type::Linear;
  gradient.start = points[0] + projected * range->first;
  gradient.end = points[0] + projected * range->second;
  return LayerPaintResult::Paint;
}

/// Set the geometry of a radial gradient.
/// @param centers Centers of the two circles of `PaintRadialGradient`.
/// @param radii Radii of the two circles.
/// @param[in,out] line Color line with at least two stops.
/// @param[out] gradient Gradient to fill in, without its stops.
LayerPaintResult ResolveRadialGradient(const std::array<Vector2d, 2>& centers,
                                       const std::array<double, 2>& radii, ColorLine& line,
                                       InlineGradient& gradient) {
  // SPEC: Two equal circles paint nothing, and neither do two circles without a radius.
  const bool sameCircle = centers[0] == centers[1] && radii[0] == radii[1];
  if (sameCircle || (radii[0] == 0.0 && radii[1] == 0.0)) {
    return LayerPaintResult::Nothing;
  }
  const auto range = NormalizeColorLine(line);
  if (!range) {
    return LayerPaintResult::Nothing;
  }
  const double growth = radii[1] - radii[0];
  const double startRadius = radii[0] + growth * range->first;
  const double endRadius = radii[0] + growth * range->second;
  // INVARIANT: The renderers get no negative radius. Only offsets outside 0 to 1 give one.
  if (startRadius < 0.0 || endRadius < 0.0) {
    return LayerPaintResult::Unsupported;
  }
  const Vector2d axis = centers[1] - centers[0];
  gradient.type = InlineGradient::Type::Radial;
  gradient.focal = centers[0] + axis * range->first;
  gradient.focalRadius = startRadius;
  gradient.start = centers[0] + axis * range->second;
  // INVARIANT: An SVG gradient with an end radius of zero is one color, but this one still shrinks
  // to a point. A hundredth of a font unit looks like a point.
  gradient.radius = std::max(endRadius, 0.01);
  return LayerPaintResult::Paint;
}

/// Outline that the paints below a `PaintGlyph` table fill.
struct PendingOutline {
  std::uint16_t glyphId = 0;     ///< Glyph of the outline.
  Transform2d glyphFromOutline;  ///< Transform of the `PaintGlyph` table.
};

struct ColrV1Context {
  const Reader& colr;
  const CpalPalette& cpal;
  std::uint32_t baseGlyphListOffset = 0;
  std::uint32_t layerListOffset = 0;
  std::uint16_t numGlyphs = 0;
  ClipListReader clipList;
  std::vector<ColrGlyphLayer> layers;
  /// The clip boxes around the layers. Each color glyph with a box adds a list, which starts with
  /// the boxes around that glyph.
  std::vector<std::vector<ColrClipBox>> clipLists;
  std::optional<std::size_t> activeClipList;  ///< Index of the list for the next layer, if any.
  /// The list of each layer. Only \ref takeLayers copies the boxes, so a glyph that is refused
  /// after many layers needs no memory for them.
  std::vector<std::optional<std::size_t>> clipListOfLayer;
  std::unordered_set<std::size_t> activeOffsets;
  std::size_t visitedPaints = 0;
  std::size_t visitedStops = 0;

  std::optional<std::size_t> findBasePaintOffset(std::uint16_t glyphId) const {
    if (baseGlyphListOffset == 0u || baseGlyphListOffset > colr.size() ||
        colr.size() - baseGlyphListOffset < 4u) {
      return std::nullopt;
    }
    const auto numRecords = colr.u32(baseGlyphListOffset);
    const std::size_t listStart = static_cast<std::size_t>(baseGlyphListOffset) + 4u;
    if (!numRecords || *numRecords == 0u || *numRecords > 65536u ||
        *numRecords > (colr.size() - listStart) / 6u) {
      return std::nullopt;
    }
    const auto found = BinarySearchGlyphRecord(colr, listStart, *numRecords, 6u, glyphId);
    const auto paintRel = found ? colr.u32(listStart + *found * 6u + 2u) : std::nullopt;
    return paintRel && *paintRel <= colr.size() - baseGlyphListOffset
               ? std::optional(static_cast<std::size_t>(baseGlyphListOffset) + *paintRel)
               : std::nullopt;
  }

  bool readLayerListRange(std::size_t paintOffset, std::uint8_t& numLayers,
                          std::uint32_t& firstLayer, std::uint32_t& totalLayers) const {
    if (layerListOffset == 0u || layerListOffset > colr.size() ||
        colr.size() - layerListOffset < 4u) {
      return false;
    }
    const auto count = colr.u8(paintOffset + 1u);
    const auto first = colr.u32(paintOffset + 2u);
    const auto total = colr.u32(layerListOffset);
    if (!count || *count == 0u || !first || !total) {
      return false;
    }
    numLayers = *count;
    firstLayer = *first;
    totalLayers = *total;
    return firstLayer <= totalLayers && numLayers <= totalLayers - firstLayer;
  }

  bool evalLayerEntry(std::uint32_t layerIndex, const Transform2d& glyphFromPaint,
                      std::size_t depth) {
    const std::size_t arrayStart = static_cast<std::size_t>(layerListOffset) + 4u;
    const auto entryDelta = CheckedMul(static_cast<std::size_t>(layerIndex), 4u);
    const auto entryOff = entryDelta ? CheckedAdd(arrayStart, *entryDelta) : std::nullopt;
    const auto rel = entryOff ? colr.u32(*entryOff) : std::nullopt;
    if (!rel || *rel > colr.size() - layerListOffset) {
      return false;
    }
    return evaluatePaint(static_cast<std::size_t>(layerListOffset) + *rel, glyphFromPaint,
                         std::nullopt, depth + 1u);
  }

  bool evalLayers(std::size_t paintOffset, const Transform2d& glyphFromPaint, std::size_t depth) {
    std::uint8_t numLayers = 0;
    std::uint32_t firstLayer = 0;
    std::uint32_t totalLayers = 0;
    if (!readLayerListRange(paintOffset, numLayers, firstLayer, totalLayers)) {
      return false;
    }
    for (std::uint8_t i = 0; i < numLayers; ++i) {
      const auto layerIndex = CheckedAdd(static_cast<std::size_t>(firstLayer), i);
      if (!layerIndex ||
          !evalLayerEntry(static_cast<std::uint32_t>(*layerIndex), glyphFromPaint, depth)) {
        return false;
      }
    }
    return true;
  }

  bool evalSolid(std::size_t paintOffset, const std::optional<PendingOutline>& outline) {
    const auto paletteIndex = colr.u16(paintOffset + 1u);
    const auto alpha = colr.f2dot14(paintOffset + 3u);
    if (!outline || !paletteIndex || !alpha || layers.size() >= kMaximumColrLayers) {
      return false;
    }
    std::optional<css::RGBA> color;
    double foregroundAlpha = 1.0;
    if (*paletteIndex != kForegroundPaletteIndex) {
      color = cpal.colorAt(*paletteIndex, *alpha);
      if (!color) {
        return false;
      }
    } else {
      foregroundAlpha = std::clamp(*alpha, 0.0, 1.0);
    }
    addLayer(ColrGlyphLayer{.glyphIndex = static_cast<int>(outline->glyphId),
                            .color = color,
                            .foregroundAlpha = foregroundAlpha,
                            .glyphFromLayer = outline->glyphFromOutline});
    return true;
  }

  /// Read the paint of a gradient table.
  /// @param format Format of the table: 4 for linear, 6 for radial.
  /// @param paintOffset Offset of the table.
  /// @param[out] layer Layer that gets the paint.
  LayerPaintResult readGradient(std::uint8_t format, std::size_t paintOffset,
                                ColrGlyphLayer& layer) {
    const auto lineRel = colr.u24(paintOffset + 1u);
    auto line =
        lineRel ? ReadColorLine(colr, cpal, paintOffset + *lineRel, visitedStops) : std::nullopt;
    if (!line || colr.size() - paintOffset < 16u) {
      return LayerPaintResult::Unsupported;
    }
    // SPEC: A color line without stops is transparent.
    if (line->stops.empty()) {
      return LayerPaintResult::Nothing;
    }

    const auto point = [&](std::size_t offset) {
      return Vector2d(*colr.i16(paintOffset + offset), *colr.i16(paintOffset + offset + 2u));
    };
    // SPEC: A color line with one stop has one color, whatever its offset and extend mode are.
    if (line->stops.size() == 1u) {
      line->stops.push_back(line->stops.front());
      line->stops.front().offset = 0.0f;
      line->stops.back().offset = 1.0f;
      line->spreadMethod = GradientSpreadMethod::Pad;
    }
    InlineGradient gradient;
    const LayerPaintResult result =
        format == 4u ? ResolveLinearGradient({point(4u), point(8u), point(12u)}, *line, gradient)
                     : ResolveRadialGradient({point(4u), point(10u)},
                                             {static_cast<double>(*colr.u16(paintOffset + 8u)),
                                              static_cast<double>(*colr.u16(paintOffset + 14u))},
                                             *line, gradient);
    gradient.spreadMethod = line->spreadMethod;
    gradient.stops = std::move(line->stops);
    layer.gradient = std::move(gradient);
    return result;
  }

  bool evalGradient(std::uint8_t format, std::size_t paintOffset, const Transform2d& glyphFromPaint,
                    const PendingOutline& outline) {
    ColrGlyphLayer layer{.glyphIndex = static_cast<int>(outline.glyphId),
                         .glyphFromLayer = outline.glyphFromOutline,
                         .glyphFromGradient = glyphFromPaint};
    const LayerPaintResult result = readGradient(format, paintOffset, layer);
    if (result == LayerPaintResult::Paint && glyphFromPaint.determinant() != 0.0) {
      addLayer(std::move(layer));
    }
    return result != LayerPaintResult::Unsupported;
  }

  bool evalTransform(std::size_t paintOffset, const Transform2d& glyphFromPaint,
                     const std::optional<PendingOutline>& outline, std::size_t depth) {
    const auto rel = colr.u24(paintOffset + 1u);
    const auto affRel = colr.u24(paintOffset + 4u);
    if (!rel || !affRel || *rel > colr.size() - paintOffset ||
        *affRel > colr.size() - paintOffset) {
      return false;
    }
    const std::size_t aff = paintOffset + *affRel;
    if (colr.size() - aff < 24u) {
      return false;
    }
    Transform2d paintFromChild;
    paintFromChild.data[0] = *colr.fixed16dot16(aff);
    paintFromChild.data[1] = *colr.fixed16dot16(aff + 4u);
    paintFromChild.data[2] = *colr.fixed16dot16(aff + 8u);
    paintFromChild.data[3] = *colr.fixed16dot16(aff + 12u);
    paintFromChild.data[4] = *colr.fixed16dot16(aff + 16u);
    paintFromChild.data[5] = *colr.fixed16dot16(aff + 20u);
    const Transform2d glyphFromChild = paintFromChild * glyphFromPaint;
    if (!IsFiniteTransform(paintFromChild) || !IsFiniteTransform(glyphFromChild)) {
      return false;
    }
    return evaluatePaint(paintOffset + *rel, glyphFromChild, outline, depth + 1u);
  }

  std::optional<Transform2d> aroundCenter(const Transform2d& centeredPaintFromCenteredChild,
                                          std::size_t centerOffset) const {
    const auto cx = colr.i16(centerOffset);
    const auto cy = colr.i16(centerOffset + 2u);
    if (!cx || !cy) {
      return std::nullopt;
    }
    const double centerX = static_cast<double>(*cx);
    const double centerY = static_cast<double>(*cy);
    return Transform2d::Translate(Vector2d(-centerX, -centerY)) * centeredPaintFromCenteredChild *
           Transform2d::Translate(Vector2d(centerX, centerY));
  }

  std::optional<double> readSkewTangent(std::size_t offset) const {
    const auto raw = colr.i16(offset);
    // INVARIANT: Reject exact odd multiples of 90 degrees (0.5 half-turns in F2DOT14), where tan is
    // undefined. In floating point it would be a huge finite number.
    if (!raw || (static_cast<std::uint16_t>(*raw) & 0x3FFFu) == 0x2000u) {
      return std::nullopt;
    }
    const double halfTurns = static_cast<double>(*raw) / 16384.0;
    const double tangent = std::tan(halfTurns * MathConstants<double>::kPi);
    return std::isfinite(tangent) ? std::optional(tangent) : std::nullopt;
  }

  std::optional<Transform2d> readScaleTransform(std::uint8_t format,
                                                std::size_t paintOffset) const {
    if (format == 20u || format == 22u) {
      const auto scale = colr.f2dot14(paintOffset + 4u);
      if (!scale) {
        return std::nullopt;
      }
      const Transform2d paintFromChild = Transform2d::Scale(*scale);
      return format == 22u ? aroundCenter(paintFromChild, paintOffset + 6u)
                           : std::optional(paintFromChild);
    }
    const auto sx = colr.f2dot14(paintOffset + 4u);
    const auto sy = colr.f2dot14(paintOffset + 6u);
    if (!sx || !sy) {
      return std::nullopt;
    }
    const Transform2d paintFromChild = Transform2d::Scale(Vector2d(*sx, *sy));
    return format == 18u ? aroundCenter(paintFromChild, paintOffset + 8u)
                         : std::optional(paintFromChild);
  }

  std::optional<Transform2d> readRotateTransform(std::uint8_t format,
                                                 std::size_t paintOffset) const {
    const auto halfTurns = colr.f2dot14(paintOffset + 4u);
    if (!halfTurns) {
      return std::nullopt;
    }
    const Transform2d paintFromChild = Transform2d::Rotate(*halfTurns * MathConstants<double>::kPi);
    return format == 26u ? aroundCenter(paintFromChild, paintOffset + 6u)
                         : std::optional(paintFromChild);
  }

  std::optional<Transform2d> readSkewTransform(std::uint8_t format, std::size_t paintOffset) const {
    const auto tanX = readSkewTangent(paintOffset + 4u);
    const auto tanY = readSkewTangent(paintOffset + 6u);
    if (!tanX || !tanY) {
      return std::nullopt;
    }
    // SPEC: OpenType, COLR table, Formats 28 to 31 (PaintSkew): x' = x - tan(xSkew) * y, y' =
    // tan(ySkew) * x + y.
    Transform2d paintFromChild;
    paintFromChild.data[1] = *tanY;
    paintFromChild.data[2] = -*tanX;
    return format == 30u ? aroundCenter(paintFromChild, paintOffset + 8u)
                         : std::optional(paintFromChild);
  }

  std::optional<Transform2d> readSimpleTransform(std::uint8_t format,
                                                 std::size_t paintOffset) const {
    if (format == 14u) {
      const auto dx = colr.i16(paintOffset + 4u);
      const auto dy = colr.i16(paintOffset + 6u);
      return dx && dy ? std::optional(Transform2d::Translate(Vector2d(*dx, *dy))) : std::nullopt;
    }
    if (format <= 22u) {
      return readScaleTransform(format, paintOffset);
    }
    return format <= 26u ? readRotateTransform(format, paintOffset)
                         : readSkewTransform(format, paintOffset);
  }

  bool evalSimpleTransform(std::uint8_t format, std::size_t paintOffset,
                           const Transform2d& glyphFromPaint,
                           const std::optional<PendingOutline>& outline, std::size_t depth) {
    const auto rel = colr.u24(paintOffset + 1u);
    const auto paintFromChild = rel && *rel <= colr.size() - paintOffset
                                    ? readSimpleTransform(format, paintOffset)
                                    : std::nullopt;
    if (!paintFromChild) {
      return false;
    }
    const Transform2d glyphFromChild = *paintFromChild * glyphFromPaint;
    if (!IsFiniteTransform(*paintFromChild) || !IsFiniteTransform(glyphFromChild)) {
      return false;
    }
    return evaluatePaint(paintOffset + *rel, glyphFromChild, outline, depth + 1u);
  }

  bool evalGlyphOrRef(std::uint8_t format, std::size_t paintOffset,
                      const Transform2d& glyphFromPaint, std::size_t depth) {
    if (format == 10u) {
      const auto rel = colr.u24(paintOffset + 1u);
      const auto glyphId = colr.u16(paintOffset + 4u);
      if (!rel || !glyphId || *glyphId >= numGlyphs || *rel > colr.size() - paintOffset) {
        return false;
      }
      return evaluatePaint(paintOffset + *rel, glyphFromPaint,
                           PendingOutline{*glyphId, glyphFromPaint}, depth + 1u);
    }
    const auto glyphId = colr.u16(paintOffset + 1u);
    return glyphId && *glyphId < numGlyphs && evalBaseGlyph(*glyphId, glyphFromPaint, depth + 1u);
  }

  /// Evaluate the paint graph of a color glyph inside its clip box.
  /// @param glyphId Glyph with a paint graph.
  /// @param drawnGlyphFromGlyph Transform to the color glyph that is drawn.
  /// @param depth Depth of the root of the graph.
  bool evalBaseGlyph(std::uint16_t glyphId, const Transform2d& drawnGlyphFromGlyph,
                     std::size_t depth) {
    const auto paintOffset = findBasePaintOffset(glyphId);
    std::optional<Box2d> box;
    if (!paintOffset || !clipList.find(glyphId, box)) {
      return false;
    }
    const std::optional<std::size_t> outerClipList = activeClipList;
    if (box) {
      std::vector<ColrClipBox> boxes =
          outerClipList ? clipLists[*outerClipList] : std::vector<ColrClipBox>();
      boxes.push_back(ColrClipBox{*box, drawnGlyphFromGlyph});
      activeClipList = clipLists.size();
      clipLists.push_back(std::move(boxes));
    }
    const bool result = evaluatePaint(*paintOffset, drawnGlyphFromGlyph, std::nullopt, depth);
    activeClipList = outerClipList;
    return result;
  }

  /// Add a layer inside the clip boxes of the glyphs that are being evaluated.
  void addLayer(ColrGlyphLayer layer) {
    layers.push_back(std::move(layer));
    clipListOfLayer.push_back(activeClipList);
  }

  /// Return the layers with the clip boxes around them.
  std::vector<ColrGlyphLayer> takeLayers() {
    for (std::size_t i = 0; i < layers.size(); ++i) {
      if (clipListOfLayer[i]) {
        layers[i].clipBoxes = clipLists[*clipListOfLayer[i]];
      }
    }
    return std::move(layers);
  }

  bool dispatchTransform(std::uint8_t format, std::size_t paintOffset,
                         const Transform2d& glyphFromPaint,
                         const std::optional<PendingOutline>& outline, std::size_t depth) {
    if (format == 12u) {
      return evalTransform(paintOffset, glyphFromPaint, outline, depth);
    }
    if (format >= 14u && format <= 30u && (format % 2u) == 0u) {
      return evalSimpleTransform(format, paintOffset, glyphFromPaint, outline, depth);
    }
    return false;
  }

  bool dispatchPaint(std::uint8_t format, std::size_t paintOffset,
                     const Transform2d& glyphFromPaint,
                     const std::optional<PendingOutline>& outline, std::size_t depth) {
    if (format == 2u) {
      return evalSolid(paintOffset, outline);
    }
    if (format == 4u || format == 6u) {
      return outline && evalGradient(format, paintOffset, glyphFromPaint, *outline);
    }
    if (format == 1u) {
      return !outline && evalLayers(paintOffset, glyphFromPaint, depth);
    }
    if (format == 10u || format == 11u) {
      return !outline && evalGlyphOrRef(format, paintOffset, glyphFromPaint, depth);
    }
    return dispatchTransform(format, paintOffset, glyphFromPaint, outline, depth);
  }

  bool evaluatePaint(std::size_t paintOffset, const Transform2d& glyphFromPaint,
                     const std::optional<PendingOutline>& outline, std::size_t depth) {
    if (++visitedPaints > kMaximumColrV1Visits || depth > kMaximumColrV1Depth ||
        paintOffset >= colr.size() || layers.size() >= kMaximumColrLayers ||
        !activeOffsets.insert(paintOffset).second) {
      return false;
    }
    struct ScopeGuard {
      std::unordered_set<std::size_t>& set;
      std::size_t value;
      ~ScopeGuard() { set.erase(value); }
    } guard{activeOffsets, paintOffset};

    const auto format = colr.u8(paintOffset);
    return format && dispatchPaint(*format, paintOffset, glyphFromPaint, outline, depth);
  }
};

/// Returns the evaluator for a version 1 table, or `std::nullopt` if the table has no paint graphs.
std::optional<ColrV1Context> OpenColrV1(const Reader& colr, const CpalPalette& cpal,
                                        std::uint16_t numGlyphs) {
  const auto baseGlyphListOffset = colr.u32(14);
  const auto layerListOffset = colr.u32(18);
  const auto clipListOffset = colr.u32(22);
  if (!baseGlyphListOffset || !layerListOffset || !clipListOffset || *baseGlyphListOffset == 0u) {
    return std::nullopt;
  }
  return ColrV1Context{colr,
                       cpal,
                       *baseGlyphListOffset,
                       *layerListOffset,
                       numGlyphs,
                       ClipListReader(colr, *clipListOffset),
                       {},
                       {},
                       std::nullopt,
                       {},
                       {}};
}

std::optional<std::vector<ColrGlyphLayer>> QueryColrV1(const Reader& colr, const CpalPalette& cpal,
                                                       std::uint16_t glyphId,
                                                       std::uint16_t numGlyphs,
                                                       std::size_t& paintsRead) {
  auto ctx = OpenColrV1(colr, cpal, numGlyphs);
  if (!ctx) {
    return std::nullopt;
  }
  const bool isComplete = ctx->evalBaseGlyph(glyphId, Transform2d(), 0);
  paintsRead += ctx->visitedPaints + ctx->visitedStops;
  return isComplete ? std::optional(ctx->takeLayers()) : std::nullopt;
}

struct ColrFontTables {
  std::span<const std::uint8_t> colr;
  CpalPalette cpal;
  std::uint16_t numGlyphs = 0;
};

bool ValidColrQuery(const FontManager& manager, FontHandle font, int glyphIndex) {
  return font && manager.isValidatedFont(font) && glyphIndex >= 0 &&
         glyphIndex <= std::numeric_limits<std::uint16_t>::max();
}

std::optional<ColrFontTables> ReadColrFontTables(const FontManager& manager, FontHandle font,
                                                 int glyphIndex) {
  if (!ValidColrQuery(manager, font, glyphIndex)) {
    return std::nullopt;
  }
  const auto colrBytes = manager.sfntTable(font, "COLR");
  const auto cpalBytes = manager.sfntTable(font, "CPAL");
  const auto maxpBytes = manager.sfntTable(font, "maxp");
  if (!colrBytes || !cpalBytes || !maxpBytes || colrBytes->size() < 14u || maxpBytes->size() < 6u) {
    return std::nullopt;
  }
  const std::uint16_t numGlyphs = *Reader(*maxpBytes).u16(4);
  const auto cpal = ReadCpalPalette0(*cpalBytes);
  return cpal && glyphIndex < numGlyphs
             ? std::optional(ColrFontTables{*colrBytes, *cpal, numGlyphs})
             : std::nullopt;
}

/// What the tables say about a glyph before any of its paints is read.
struct ColorRecord {
  bool found = false;            ///< Whether the glyph has a record of version 0 or 1.
  std::optional<Box2d> clipBox;  ///< Clip box of the glyph, if it has one that can be read.
};

ColorRecord FindColorRecord(const Reader& colr, const ColrFontTables& tables,
                            std::uint16_t glyphId) {
  ColorRecord record;
  const std::uint16_t version = *colr.u16(0);
  if (version == 1u && colr.size() >= 34u) {
    const auto ctx = OpenColrV1(colr, tables.cpal, tables.numGlyphs);
    record.found = ctx && ctx->findBasePaintOffset(glyphId);
    if (record.found && !ctx->clipList.find(glyphId, record.clipBox)) {
      record.clipBox.reset();
    }
  }
  if (!record.found && version <= 1u) {
    const auto hdr = ReadColrV0Header(colr);
    record.found = hdr && FindColrV0Record(colr, *hdr, glyphId);
  }
  return record;
}

/// Convert a transform in design units with y pointing up to pixels with y pointing down.
Transform2d PixelsFromDesignTransform(const Transform2d& destFromSourceDesign,
                                      double pixelsPerDesignUnit) {
  Transform2d destFromSourcePixels;
  destFromSourcePixels.data[0] = destFromSourceDesign.data[0];
  destFromSourcePixels.data[1] = -destFromSourceDesign.data[1];
  destFromSourcePixels.data[2] = -destFromSourceDesign.data[2];
  destFromSourcePixels.data[3] = destFromSourceDesign.data[3];
  destFromSourcePixels.data[4] = destFromSourceDesign.data[4] * pixelsPerDesignUnit;
  destFromSourcePixels.data[5] = -destFromSourceDesign.data[5] * pixelsPerDesignUnit;
  return destFromSourcePixels;
}

/// Clipping work for one point of a path and one box, in the unit of
/// \ref FontManager::GlyphOutlineComplexity::work.
constexpr std::size_t kClipWorkPerPoint = 40;

/// Cut a path in the pixels of the drawn color glyph at a clip box.
Path ClipToColrBox(const Path& path, const ColrClipBox& clip, double pixelsPerDesignUnit,
                   const std::function<bool(std::size_t)>& admitClip) {
  const Box2d box(Vector2d(clip.box.topLeft.x, -clip.box.bottomRight.y) * pixelsPerDesignUnit,
                  Vector2d(clip.box.bottomRight.x, -clip.box.topLeft.y) * pixelsPerDesignUnit);
  const Transform2d glyphFromBox =
      PixelsFromDesignTransform(clip.glyphFromBox, pixelsPerDesignUnit);
  const Transform2d boxFromGlyph = glyphFromBox.inverse();
  // INVARIANT: A box without an area has no inverse transform, and nothing is inside it.
  if (!IsFiniteTransform(boxFromGlyph)) {
    return Path();
  }
  const bool turned = !clip.glyphFromBox.isIdentity();
  const Path inBox = turned ? path.transformed(boxFromGlyph) : path;
  if (RectContainsPath(box, inBox)) {
    return path;
  }
  // INVARIANT: Each box can make the path longer, so the charge depends on its size here and not on
  // that of the outline in the font.
  if (admitClip && !admitClip(inBox.points().size() * kClipWorkPerPoint)) {
    return Path();
  }
  const Path clipped = ClipPathToRect(inBox, box);
  return turned ? clipped.transformed(glyphFromBox) : clipped;
}

}  // namespace

std::optional<std::vector<ColrGlyphLayer>> QueryColrGlyphLayers(const FontManager& manager,
                                                                FontHandle font, int glyphIndex,
                                                                std::size_t* paintsRead) {
  const auto tables = ReadColrFontTables(manager, font, glyphIndex);
  if (!tables) {
    return std::nullopt;
  }
  std::size_t uncounted = 0;
  std::size_t& count = paintsRead ? *paintsRead : uncounted;
  const Reader colr(tables->colr);
  const std::uint16_t version = *colr.u16(0);
  const auto glyphId = static_cast<std::uint16_t>(glyphIndex);
  if (version == 1u && colr.size() >= 34u) {
    if (auto v1Layers = QueryColrV1(colr, tables->cpal, glyphId, tables->numGlyphs, count)) {
      return v1Layers;
    }
  }
  return version <= 1u ? QueryColrV0(colr, tables->cpal, glyphId, tables->numGlyphs, count)
                       : std::nullopt;
}

Path PlaceColrLayerOutline(const Path& outline, const ColrGlyphLayer& layer,
                           double pixelsPerDesignUnit,
                           const std::function<bool(std::size_t)>& admitClip) {
  Path placed = outline;
  if (!layer.glyphFromLayer.isIdentity()) {
    placed =
        placed.transformed(PixelsFromDesignTransform(layer.glyphFromLayer, pixelsPerDesignUnit));
  }
  for (const ColrClipBox& clip : layer.clipBoxes) {
    placed = ClipToColrBox(placed, clip, pixelsPerDesignUnit, admitClip);
  }
  return placed;
}

std::optional<Box2d> QueryFontBounds(const FontManager& manager, FontHandle font) {
  const auto headBytes = manager.sfntTable(font, "head");
  if (!headBytes) {
    return std::nullopt;
  }
  const Reader head(*headBytes);
  const auto left = head.i16(36);
  const auto bottom = head.i16(38);
  const auto right = head.i16(40);
  const auto top = head.i16(42);
  if (!left || !bottom || !right || !top || *left >= *right || *bottom >= *top) {
    return std::nullopt;
  }
  return Box2d(Vector2d(*left, *bottom), Vector2d(*right, *top));
}

std::optional<Box2d> ColrLayersBounds(std::span<const ColrGlyphLayer> layers,
                                      const std::optional<Box2d>& fontBounds) {
  std::optional<Box2d> bounds;
  for (const ColrGlyphLayer& layer : layers) {
    const bool hasBox = !layer.clipBoxes.empty();
    const std::optional<Box2d> box =
        hasBox ? std::optional(layer.clipBoxes.front().box) : fontBounds;
    const Transform2d& glyphFromBox =
        hasBox ? layer.clipBoxes.front().glyphFromBox : layer.glyphFromLayer;
    if (!box || !IsFiniteTransform(glyphFromBox)) {
      continue;
    }
    const Box2d boxInGlyph = glyphFromBox.transformBox(*box);
    if (bounds) {
      bounds->addBox(boxInGlyph);
    } else {
      bounds = boxInGlyph;
    }
  }
  return bounds;
}

std::optional<Box2d> QueryColrGlyphBox(const FontManager& manager, FontHandle font,
                                       int glyphIndex) {
  const auto tables = ReadColrFontTables(manager, font, glyphIndex);
  if (!tables) {
    return std::nullopt;
  }
  const Reader colr(tables->colr);
  const auto glyphId = static_cast<std::uint16_t>(glyphIndex);
  const ColorRecord record = FindColorRecord(colr, *tables, glyphId);
  if (!record.found) {
    return std::nullopt;
  }
  std::optional<Box2d> bounds = QueryFontBounds(manager, font);
  if (bounds && record.clipBox) {
    bounds->addBox(*record.clipBox);
  }
  return bounds ? bounds : record.clipBox;
}

bool HasColrGlyphRecord(const FontManager& manager, FontHandle font, int glyphIndex) {
  const auto tables = ReadColrFontTables(manager, font, glyphIndex);
  return tables &&
         FindColorRecord(Reader(tables->colr), *tables, static_cast<std::uint16_t>(glyphIndex))
             .found;
}

InlineGradient ResolveColrGradientColors(const InlineGradient& gradient,
                                         const std::optional<css::RGBA>& foreground,
                                         double opacity) {
  InlineGradient resolved = gradient;
  const css::RGBA textColor = foreground.value_or(css::RGBA(0, 0, 0, 0));
  for (GradientStop& stop : resolved.stops) {
    const double stopOpacity = stop.color.isCurrentColor() ? 1.0 : std::clamp(opacity, 0.0, 1.0);
    stop.color =
        css::Color(stop.color.resolve(textColor, NarrowToFloat(stop.opacity * stopOpacity)));
    stop.opacity = 1.0f;
  }
  return resolved;
}

}  // namespace donner::svg
