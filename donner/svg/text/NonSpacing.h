#pragma once
/// @file

#include <algorithm>
#include <array>
#include <cstdint>

namespace donner::svg {

/// An inclusive range of codepoints.
struct PositioningCodepointInterval {
  uint32_t first;  //!< First codepoint of the range.
  uint32_t last;   //!< Last codepoint of the range.
};
/// Combining characters that share the position of their base character. Some of the ranges cover a
/// whole block or most of one, whatever the general category of each character.
inline constexpr std::array<PositioningCodepointInterval, 17> kPositioningCombiningIntervals = {{
    {0x0300, 0x036F},
    {0x0483, 0x0489},
    {0x0591, 0x05C7},
    {0x0610, 0x061A},
    {0x064B, 0x065F},
    {0x0670, 0x0670},
    {0x06D6, 0x06ED},
    {0x0730, 0x074A},
    {0x0E31, 0x0E31},
    {0x0E34, 0x0E3A},
    {0x0EB1, 0x0EB1},
    {0x0EB4, 0x0EBC},
    {0x1AB0, 0x1AFF},
    {0x1DC0, 0x1DFF},
    {0x20D0, 0x20FF},
    {0x3099, 0x309A},
    {0xFE20, 0xFE2F},
}};

/// Whether \p cp is in \ref kPositioningCombiningIntervals.
inline bool IsPositioningCombiningCodepoint(uint32_t cp) {
  return std::any_of(kPositioningCombiningIntervals.begin(), kPositioningCombiningIntervals.end(),
                     [cp](const PositioningCodepointInterval& interval) {
                       return cp >= interval.first && cp <= interval.last;
                     });
}

/// Whether \p cp is a zero-width joiner or non-joiner, or the combining grapheme joiner.
inline bool IsPositioningJoiner(uint32_t cp) {
  return cp == 0x200C || cp == 0x200D || cp == 0x034F;
}

/// Whether \p cp is a variation selector.
inline bool IsPositioningVariationSelector(uint32_t cp) {
  return (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xE0100 && cp <= 0xE01EF);
}

/// Whether \p cp is a combining mark, a zero-width joiner or a variation selector. In vertical text
/// it takes the position and the orientation of the character before it. It still has its own
/// addressable character index.
inline bool IsNonSpacingCodepoint(uint32_t cp) {
  return IsPositioningCombiningCodepoint(cp) || IsPositioningJoiner(cp) ||
         IsPositioningVariationSelector(cp);
}

}  // namespace donner::svg
