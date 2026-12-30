#pragma once
/// @file

#include <cstdint>
#include <ostream>

namespace donner::svg {

/// CSS white-space keywords controlling collapsing and line breaking.
enum class WhiteSpace : uint8_t { Normal, Pre, Nowrap, PreWrap, BreakSpaces, PreLine };

/// CSS Text 4 `white-space-collapse` longhand keywords.
enum class WhiteSpaceCollapse : uint8_t {
  Collapse,
  Discard,
  Preserve,
  PreserveBreaks,
  PreserveSpaces,
  BreakSpaces,
};

/// Map a CSS `white-space` shorthand keyword to its `white-space-collapse` longhand value.
constexpr WhiteSpaceCollapse CollapseForWhiteSpace(WhiteSpace value) {
  switch (value) {
    case WhiteSpace::Normal:
    case WhiteSpace::Nowrap: return WhiteSpaceCollapse::Collapse;
    case WhiteSpace::Pre:
    case WhiteSpace::PreWrap: return WhiteSpaceCollapse::Preserve;
    case WhiteSpace::BreakSpaces: return WhiteSpaceCollapse::BreakSpaces;
    case WhiteSpace::PreLine: return WhiteSpaceCollapse::PreserveBreaks;
  }
  return WhiteSpaceCollapse::Collapse;
}

/// Whether spaces and tabs retain their authored widths.
constexpr bool PreservesSpaces(WhiteSpace value) {
  return value == WhiteSpace::Pre || value == WhiteSpace::PreWrap ||
         value == WhiteSpace::BreakSpaces;
}

/// Whether source segment breaks force a new line.
constexpr bool PreservesSegmentBreaks(WhiteSpace value) {
  return PreservesSpaces(value) || value == WhiteSpace::PreLine;
}

/// Whether unforced line breaking is permitted.
constexpr bool AllowsSoftWrap(WhiteSpace value) {
  return value != WhiteSpace::Pre && value != WhiteSpace::Nowrap;
}

/// Computed text stores each Unicode forced break as one of two control characters, which are one
/// byte and one UTF-16 unit long, like a line feed. This one also ends a bidi paragraph.
inline constexpr char kParagraphBreak = '\v';

/// The forced break of computed text that leaves the bidi paragraph open.
inline constexpr char kLineBreak = '\f';

/// The control character that computed text stores for \p codepoint, or 0 if \p codepoint is not a
/// character that breaks a line whatever the `white-space` value.
/// SPEC: CSS Text 3 section 5.5 for the line breaking classes BK and NL, and UAX #9 rule P1 for the
/// characters that separate paragraphs.
constexpr char ForcedBreakControl(char32_t codepoint) {
  switch (codepoint) {
    case U'\x85':
    case U'\u2029': return kParagraphBreak;
    case U'\v':
    case U'\f':
    case U'\u2028': return kLineBreak;
    default: return 0;
  }
}

/// Whether \p codepoint of computed text forces a new line under \p mode.
constexpr bool ForcesLineBreak(char32_t codepoint, WhiteSpace mode) {
  return codepoint == U'\v' || codepoint == U'\f' ||
         (codepoint == U'\n' && PreservesSegmentBreaks(mode));
}

/// Writes the CSS keyword for \p value.
inline std::ostream& operator<<(std::ostream& os, WhiteSpace value) {
  switch (value) {
    case WhiteSpace::Normal: return os << "normal";
    case WhiteSpace::Pre: return os << "pre";
    case WhiteSpace::Nowrap: return os << "nowrap";
    case WhiteSpace::PreWrap: return os << "pre-wrap";
    case WhiteSpace::BreakSpaces: return os << "break-spaces";
    case WhiteSpace::PreLine: return os << "pre-line";
  }
  return os;
}

/// Writes the CSS keyword for \p value.
inline std::ostream& operator<<(std::ostream& os, WhiteSpaceCollapse value) {
  switch (value) {
    case WhiteSpaceCollapse::Collapse: return os << "collapse";
    case WhiteSpaceCollapse::Discard: return os << "discard";
    case WhiteSpaceCollapse::Preserve: return os << "preserve";
    case WhiteSpaceCollapse::PreserveBreaks: return os << "preserve-breaks";
    case WhiteSpaceCollapse::PreserveSpaces: return os << "preserve-spaces";
    case WhiteSpaceCollapse::BreakSpaces: return os << "break-spaces";
  }
  return os;
}

}  // namespace donner::svg
