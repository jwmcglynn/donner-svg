#pragma once
/// @file
/// OpenType `BASE` table reader for font-provided baseline coordinates.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/TextBackend.h"

namespace donner::svg {

/// Horizontal-axis baseline coordinates of an OpenType `BASE` table, as heights above y = 0 of the
/// glyph coordinate system.
struct OpenTypeBaseMetrics {
  std::optional<int> ideographic;      ///< `ideo` baseline in design units.
  std::optional<int> ideographicOver;  ///< `idtp` baseline in design units.
  std::optional<int> icfBottom;        ///< `icfb` baseline in design units.
  std::optional<int> icfTop;           ///< `icft` baseline in design units.
  std::optional<int> hanging;          ///< `hang` baseline in design units.
  std::optional<int> mathematical;     ///< `math` baseline in design units.
};

namespace opentype_base_detail {

/// Script records and baseline tags examined in one table. OpenType registers fewer than 200
/// script tags and 7 baseline tags, so only malformed tables have more.
/// INVARIANT: metric queries reread this untrusted table, so each read does bounded work.
inline constexpr uint16_t kMaximumBaseRecords = 256;

inline uint16_t ReadBaseUint16Be(std::span<const uint8_t> table, std::size_t offset) {
  return static_cast<uint16_t>((static_cast<uint16_t>(table[offset]) << 8) | table[offset + 1]);
}

inline int16_t ReadBaseInt16Be(std::span<const uint8_t> table, std::size_t offset) {
  return static_cast<int16_t>(ReadBaseUint16Be(table, offset));
}

inline uint32_t ReadBaseTagBe(std::span<const uint8_t> table, std::size_t offset) {
  return (static_cast<uint32_t>(table[offset]) << 24) |
         (static_cast<uint32_t>(table[offset + 1]) << 16) |
         (static_cast<uint32_t>(table[offset + 2]) << 8) | static_cast<uint32_t>(table[offset + 3]);
}

constexpr uint32_t MakeBaseTag(char a, char b, char c, char d) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(d));
}

inline bool HasBaseRange(std::span<const uint8_t> table, std::size_t offset, std::size_t length) {
  return offset <= table.size() && length <= table.size() - offset;
}

inline std::size_t ReadScriptBaseValuesOffset(std::span<const uint8_t> table,
                                              std::size_t scriptListOffset,
                                              std::size_t recordOffset) {
  const std::size_t scriptRel = ReadBaseUint16Be(table, recordOffset + 4);
  const std::size_t scriptOffset = scriptListOffset + scriptRel;
  if (scriptRel == 0 || !HasBaseRange(table, scriptOffset, 2)) {
    return 0;
  }
  const std::size_t baseValuesRel = ReadBaseUint16Be(table, scriptOffset);
  const std::size_t baseValuesOffset = scriptOffset + baseValuesRel;
  if (baseValuesRel == 0 || !HasBaseRange(table, baseValuesOffset, 4)) {
    return 0;
  }
  return baseValuesOffset;
}

inline std::size_t SelectBaseValuesOffset(std::span<const uint8_t> table,
                                          std::size_t scriptListOffset, uint16_t scriptCount) {
  constexpr uint32_t kDfltTag = MakeBaseTag('D', 'F', 'L', 'T');
  constexpr uint32_t kLatnTag = MakeBaseTag('l', 'a', 't', 'n');
  std::size_t latnOffset = 0;
  std::size_t firstOffset = 0;

  for (uint16_t i = 0; i < std::min(scriptCount, kMaximumBaseRecords); ++i) {
    const std::size_t recOffset = scriptListOffset + 2 + static_cast<std::size_t>(i) * 6;
    const std::size_t valuesOffset = ReadScriptBaseValuesOffset(table, scriptListOffset, recOffset);
    if (valuesOffset == 0) {
      continue;
    }
    const uint32_t tag = ReadBaseTagBe(table, recOffset);
    if (tag == kDfltTag) {
      return valuesOffset;
    }
    if (tag == kLatnTag && latnOffset == 0) {
      latnOffset = valuesOffset;
    }
    if (firstOffset == 0) {
      firstOffset = valuesOffset;
    }
  }
  return latnOffset != 0 ? latnOffset : firstOffset;
}

inline std::size_t BaseCoordByteLength(uint16_t format) {
  switch (format) {
    case 1: return 4;
    case 2: return 8;
    case 3: return 6;
    default: return 0;
  }
}

inline std::optional<int> ReadBaseCoordinate(std::span<const uint8_t> table,
                                             std::size_t baseValuesOffset, uint16_t index) {
  const std::size_t coordRel = ReadBaseUint16Be(table, baseValuesOffset + 4 + index * 2);
  const std::size_t coordOffset = baseValuesOffset + coordRel;
  if (coordRel == 0 || !HasBaseRange(table, coordOffset, 4)) {
    return std::nullopt;
  }
  const std::size_t byteLength = BaseCoordByteLength(ReadBaseUint16Be(table, coordOffset));
  if (byteLength == 0 || !HasBaseRange(table, coordOffset, byteLength)) {
    return std::nullopt;
  }
  return ReadBaseInt16Be(table, coordOffset + 2);
}

inline void RecordBaseTagCoordinate(uint32_t tag, int coord, OpenTypeBaseMetrics& result) {
  switch (tag) {
    case MakeBaseTag('i', 'd', 'e', 'o'): result.ideographic = coord; break;
    case MakeBaseTag('i', 'd', 't', 'p'): result.ideographicOver = coord; break;
    case MakeBaseTag('i', 'c', 'f', 'b'): result.icfBottom = coord; break;
    case MakeBaseTag('i', 'c', 'f', 't'): result.icfTop = coord; break;
    case MakeBaseTag('h', 'a', 'n', 'g'): result.hanging = coord; break;
    case MakeBaseTag('m', 'a', 't', 'h'): result.mathematical = coord; break;
    default: break;
  }
}

struct HorizAxisTables {
  std::size_t tagListOffset = 0;
  uint16_t baseTagCount = 0;
  std::size_t scriptListOffset = 0;
  uint16_t scriptCount = 0;
};

struct CountedSubtable {
  std::size_t offset = 0;
  uint16_t count = 0;
};

inline std::optional<CountedSubtable> ReadCountedSubtable(std::span<const uint8_t> table,
                                                          std::size_t baseOffset,
                                                          std::size_t relFieldOffset,
                                                          std::size_t entrySize) {
  const std::size_t rel = ReadBaseUint16Be(table, baseOffset + relFieldOffset);
  const std::size_t offset = baseOffset + rel;
  if (rel == 0 || !HasBaseRange(table, offset, 2)) {
    return std::nullopt;
  }
  const uint16_t count = ReadBaseUint16Be(table, offset);
  if (count == 0 || !HasBaseRange(table, offset + 2, static_cast<std::size_t>(count) * entrySize)) {
    return std::nullopt;
  }
  return CountedSubtable{offset, count};
}

inline std::optional<HorizAxisTables> LocateHorizAxisTables(std::span<const uint8_t> table) {
  if (table.size() < 8 || ReadBaseUint16Be(table, 0) != 1) {
    return std::nullopt;
  }
  const std::size_t axisOffset = ReadBaseUint16Be(table, 4);
  if (axisOffset == 0 || !HasBaseRange(table, axisOffset, 4)) {
    return std::nullopt;
  }
  const auto tagList = ReadCountedSubtable(table, axisOffset, 0, 4);
  const auto scriptList = ReadCountedSubtable(table, axisOffset, 2, 6);
  if (!tagList || !scriptList) {
    return std::nullopt;
  }
  return HorizAxisTables{tagList->offset, tagList->count, scriptList->offset, scriptList->count};
}

}  // namespace opentype_base_detail

/// Parse horizontal baseline coordinates from a raw OpenType `BASE` table.
///
/// Reads the default baselines of the `DFLT` script, else `latn`, else the first script. Supports
/// `BaseCoord` formats 1, 2, and 3; the contour point and variation adjustments of formats 2 and 3
/// are ignored. Coordinates are not relative to `romn`, because text is positioned by y = 0 of the
/// glyph coordinate system. Malformed or out-of-bounds tables return an empty result.
///
/// @param table Raw bytes of the `BASE` SFNT table.
/// @return Parsed baseline coordinates, or empty optionals when absent or malformed.
inline OpenTypeBaseMetrics ParseOpenTypeBaseTable(std::span<const uint8_t> table) {
  OpenTypeBaseMetrics result;
  const auto axis = opentype_base_detail::LocateHorizAxisTables(table);
  if (!axis) {
    return result;
  }
  const std::size_t baseValuesOffset = opentype_base_detail::SelectBaseValuesOffset(
      table, axis->scriptListOffset, axis->scriptCount);
  if (baseValuesOffset == 0) {
    return result;
  }
  const uint16_t baseCoordCount =
      opentype_base_detail::ReadBaseUint16Be(table, baseValuesOffset + 2);
  if (baseCoordCount == 0 ||
      !opentype_base_detail::HasBaseRange(table, baseValuesOffset + 4,
                                          static_cast<std::size_t>(baseCoordCount) * 2)) {
    return result;
  }

  const uint16_t count =
      std::min({baseCoordCount, axis->baseTagCount, opentype_base_detail::kMaximumBaseRecords});
  for (uint16_t i = 0; i < count; ++i) {
    if (const auto coord = opentype_base_detail::ReadBaseCoordinate(table, baseValuesOffset, i)) {
      const uint32_t tag =
          opentype_base_detail::ReadBaseTagBe(table, axis->tagListOffset + 2 + i * 4);
      opentype_base_detail::RecordBaseTagCoordinate(tag, *coord, result);
    }
  }
  return result;
}

/// Compute the central baseline, halfway between `ideo` and `idtp`. When the font gives only one of
/// them the other is one em away. The `icfb`/`icft` midpoint is used when it gives neither.
///
/// @param parsed Baselines read from the `BASE` table.
/// @param unitsPerEm Design units in one em, or a nonpositive value when unknown.
/// @return The central baseline in design units, or std::nullopt when the table does not give one.
inline std::optional<double> ComputeCentralBaseline(const OpenTypeBaseMetrics& parsed,
                                                    int unitsPerEm) {
  if (parsed.ideographicOver.has_value() && parsed.ideographic.has_value()) {
    return (*parsed.ideographicOver + *parsed.ideographic) * 0.5;
  }
  if (unitsPerEm > 0 && parsed.ideographic.has_value()) {
    return *parsed.ideographic + unitsPerEm * 0.5;
  }
  if (unitsPerEm > 0 && parsed.ideographicOver.has_value()) {
    return *parsed.ideographicOver - unitsPerEm * 0.5;
  }
  if (parsed.icfTop.has_value() && parsed.icfBottom.has_value()) {
    return (*parsed.icfTop + *parsed.icfBottom) * 0.5;
  }
  return std::nullopt;
}

/// Populate `FontVMetrics` baseline fields from the font's OpenType `BASE` table when present.
///
/// @param fontManager Owner of the validated font tables.
/// @param font Font to read.
/// @param metrics Metrics to update; `unitsPerEm` must already be set.
inline void PopulateFontBaselines(const FontManager& fontManager, FontHandle font,
                                  FontVMetrics& metrics) {
  const auto baseTable = fontManager.sfntTable(font, "BASE");
  if (!baseTable) {
    return;
  }
  const OpenTypeBaseMetrics parsed = ParseOpenTypeBaseTable(*baseTable);
  metrics.ideographicBaseline = parsed.ideographic;
  if (!parsed.ideographic && parsed.ideographicOver && metrics.unitsPerEm > 0) {
    metrics.ideographicBaseline = *parsed.ideographicOver - metrics.unitsPerEm;
  }
  metrics.centralBaseline = ComputeCentralBaseline(parsed, metrics.unitsPerEm);
  metrics.hangingBaseline = parsed.hanging;
  metrics.mathematicalBaseline = parsed.mathematical;
}

}  // namespace donner::svg
