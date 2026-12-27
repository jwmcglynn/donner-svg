#pragma once
/// @file

#include <cstdint>
#include <ostream>

#include "donner/base/Utils.h"

namespace donner::svg {

/**
 * CSS `writing-mode` property values, controlling the direction of text flow.
 *
 * SVG1 values (`lr-tb`, `rl-tb`, `tb-rl`, etc.) are mapped to these CSS3 equivalents
 * during parsing.
 */
enum class WritingMode : uint8_t {
  HorizontalTb,  ///< [DEFAULT] Left-to-right, top-to-bottom (horizontal text).
  VerticalRl,    ///< Top-to-bottom, right-to-left (vertical CJK style).
  VerticalLr,    ///< Top-to-bottom, left-to-right.
  SidewaysRl,    ///< Vertical lines stacked right-to-left, all glyphs rotated 90 deg clockwise.
  SidewaysLr,    ///< Vertical lines stacked left-to-right, all glyphs rotated 90 deg CCW.
};

/// Returns true if the writing mode lays out vertical lines.
inline bool isVertical(WritingMode mode) {
  return mode == WritingMode::VerticalRl || mode == WritingMode::VerticalLr ||
         mode == WritingMode::SidewaysRl || mode == WritingMode::SidewaysLr;
}

/// Returns true if the writing mode is a CSS Writing Modes 4 `sideways-*` mode.
inline bool isSidewaysWritingMode(WritingMode mode) {
  return mode == WritingMode::SidewaysRl || mode == WritingMode::SidewaysLr;
}

/// Returns true if vertical lines stack from right to left (`vertical-rl` or `sideways-rl`).
inline bool isBlockFlowRightToLeft(WritingMode mode) {
  return mode == WritingMode::VerticalRl || mode == WritingMode::SidewaysRl;
}

/// ostream output operator for \ref WritingMode, outputs the CSS value name.
inline std::ostream& operator<<(std::ostream& os, WritingMode value) {
  switch (value) {
    case WritingMode::HorizontalTb: return os << "horizontal-tb";
    case WritingMode::VerticalRl: return os << "vertical-rl";
    case WritingMode::VerticalLr: return os << "vertical-lr";
    case WritingMode::SidewaysRl: return os << "sideways-rl";
    case WritingMode::SidewaysLr: return os << "sideways-lr";
  }

  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

}  // namespace donner::svg
