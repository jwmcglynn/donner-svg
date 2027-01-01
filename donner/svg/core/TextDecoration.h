#pragma once
/**
 * @file TextDecoration.h
 *
 * Defines the \ref donner::svg::TextDecoration bitmask for the `text-decoration` CSS property.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <ostream>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/css/Color.h"

namespace donner::svg {

/**
 * Bitmask for the `text-decoration` property line types.
 *
 * Values can be combined: `Underline | Overline` represents both an underline and overline.
 * The CSS `text-decoration` shorthand parses space-separated values into this bitmask.
 *
 * @see https://www.w3.org/TR/SVG2/text.html#TextDecorationProperties
 */
enum class TextDecoration : uint8_t {
  None = 0,                ///< [DEFAULT] No text decoration.
  Underline = 1 << 0,      ///< Draw a line below the text.
  Overline = 1 << 1,       ///< Draw a line above the text.
  LineThrough = 1 << 2,    ///< Draw a line through the middle of the text.
  Blink = 1 << 3,          ///< Valid CSS keyword; user agent does not blink the text.
  SpellingError = 1 << 4,  ///< Mark a spelling error. Not combined with other lines.
  GrammarError = 1 << 5,   ///< Mark a grammar error. Not combined with other lines.
};

/**
 * The `text-decoration-style` property: how each decoration line is drawn.
 *
 * CSS Text Decoration 3 leaves exact proportions to the user agent. Donner derives every style
 * from the solid band of thickness `t`: `Double` draws two bands of thickness `t` separated by a
 * gap of `t`, `Dotted` draws round dots of diameter `t` every `2t`, `Dashed` draws dashes `3t`
 * long every `5t`, and `Wavy` draws a band of thickness `t` that follows a wave of amplitude `t`
 * with a half-period near `2t`.
 *
 * @see https://www.w3.org/TR/css-text-decor-3/#text-decoration-style-property
 */
enum class TextDecorationStyle : uint8_t {
  Solid,   ///< [DEFAULT] A single line.
  Double,  ///< Two parallel lines.
  Dotted,  ///< A series of round dots.
  Dashed,  ///< A series of dashes.
  Wavy,    ///< A wavy line.
};

/// Print a CSS `text-decoration-style` keyword.
inline std::ostream& operator<<(std::ostream& os, TextDecorationStyle style) {
  switch (style) {
    case TextDecorationStyle::Solid: return os << "solid";
    case TextDecorationStyle::Double: return os << "double";
    case TextDecorationStyle::Dotted: return os << "dotted";
    case TextDecorationStyle::Dashed: return os << "dashed";
    case TextDecorationStyle::Wavy: return os << "wavy";
  }
  UTILS_UNREACHABLE();
}

/// CSS thickness of decoration lines originating on an element.
struct TextDecorationThickness {
  /// Select automatic font metrics, preferred underline metrics, or an explicit dimension.
  enum class Kind { Auto, FromFont, Length };
  Kind kind = Kind::Auto;  ///< Thickness interpretation.
  Lengthd value;           ///< Length or percentage when kind is Length.
  bool operator==(const TextDecorationThickness&) const = default;
};

/// Print a CSS decoration thickness value.
inline std::ostream& operator<<(std::ostream& os, const TextDecorationThickness& thickness) {
  switch (thickness.kind) {
    case TextDecorationThickness::Kind::Auto: return os << "auto";
    case TextDecorationThickness::Kind::FromFont: return os << "from-font";
    case TextDecorationThickness::Kind::Length: return os << thickness.value;
  }
  UTILS_UNREACHABLE();
}

/// Return whether a resolved width can enter renderer geometry.
inline bool IsValidDecorationWidth(double value) {
  return value > 0 && std::isfinite(value) && value <= std::numeric_limits<float>::max() / 4.0;
}

/// Resolve a decoration width using the originating declaration and font metrics.
/// @param thickness Origin's computed thickness (explicit dimensions are in local pixels).
/// @param automatic Automatic width for this line type.
/// @param underline Preferred underline width for from-font.
/// @param deviceScale Device pixels per local thickness unit.
inline double ResolveDecorationThickness(const TextDecorationThickness& thickness, double automatic,
                                         double underline, double deviceScale) {
  double result = automatic;
  if (thickness.kind == TextDecorationThickness::Kind::FromFont && underline > 0 &&
      std::isfinite(underline)) {
    result = underline;
  } else if (thickness.kind == TextDecorationThickness::Kind::Length) {
    if (!(deviceScale > 0) || !std::isfinite(deviceScale) ||
        !std::isfinite(thickness.value.value)) {
      return 0;
    }
    result = std::max(thickness.value.value, 1.0 / deviceScale);
  }
  return IsValidDecorationWidth(result) ? result : 0;
}

/// Bitwise OR for combining TextDecoration values.
constexpr TextDecoration operator|(TextDecoration a, TextDecoration b) {
  return static_cast<TextDecoration>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

/// Bitwise AND for testing TextDecoration flags.
constexpr TextDecoration operator&(TextDecoration a, TextDecoration b) {
  return static_cast<TextDecoration>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

/// Bitwise OR assignment.
constexpr TextDecoration& operator|=(TextDecoration& a, TextDecoration b) {
  a = a | b;
  return a;
}

/// Returns true if any of the flags in \p flags are set in \p value.
constexpr bool hasFlag(TextDecoration value, TextDecoration flags) {
  return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flags)) != 0;
}

/// Bitmask of decoration line flags that produce visible geometry.
inline constexpr TextDecoration kDrawableTextDecorationLines =
    TextDecoration::Underline | TextDecoration::Overline | TextDecoration::LineThrough |
    TextDecoration::SpellingError | TextDecoration::GrammarError;

/// Returns true if \p value includes at least one drawable decoration line.
constexpr bool hasDrawableDecoration(TextDecoration value) {
  return hasFlag(value, kDrawableTextDecorationLines);
}

/**
 * Ostream output operator for \ref TextDecoration bitmask, outputs CSS values.
 */
inline std::ostream& operator<<(std::ostream& os, TextDecoration value) {
  if (value == TextDecoration::None) {
    return os << "none";
  }
  bool first = true;
  auto emit = [&](TextDecoration flag, const char* name) {
    if (hasFlag(value, flag)) {
      if (!first) {
        os << ' ';
      }
      os << name;
      first = false;
    }
  };
  emit(TextDecoration::Underline, "underline");
  emit(TextDecoration::Overline, "overline");
  emit(TextDecoration::LineThrough, "line-through");
  emit(TextDecoration::Blink, "blink");
  emit(TextDecoration::SpellingError, "spelling-error");
  emit(TextDecoration::GrammarError, "grammar-error");
  return os;
}

/// CSS `text-underline-offset`: `auto | <length> | <percentage>`.
struct TextUnderlineOffset {
  /// Select automatic placement or an explicit offset from it.
  enum class Kind : uint8_t { Auto, Length };
  Kind kind = Kind::Auto;  ///< Offset interpretation.
  Lengthd value;           ///< Length or percentage when kind is Length.
  bool operator==(const TextUnderlineOffset&) const = default;
};

/// Print a CSS `text-underline-offset` value.
inline std::ostream& operator<<(std::ostream& os, const TextUnderlineOffset& offset) {
  switch (offset.kind) {
    case TextUnderlineOffset::Kind::Auto: return os << "auto";
    case TextUnderlineOffset::Kind::Length: return os << offset.value;
  }
  UTILS_UNREACHABLE();
}

/// Bitmask for CSS `text-underline-position`: `auto | [ from-font | under ] || [ left | right ]`.
enum class TextUnderlinePosition : uint8_t {
  Auto = 0,           ///< [DEFAULT] Automatic placement.
  FromFont = 1 << 0,  ///< Use the font's preferred underline position.
  Under = 1 << 1,     ///< Place below the text content box (descenders).
  Left = 1 << 2,      ///< In vertical writing modes, place on the left side.
  Right = 1 << 3,     ///< In vertical writing modes, place on the right side.
};

/// Bitwise OR for combining \ref TextUnderlinePosition values.
constexpr TextUnderlinePosition operator|(TextUnderlinePosition a, TextUnderlinePosition b) {
  return static_cast<TextUnderlinePosition>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

/// Bitwise AND for testing \ref TextUnderlinePosition flags.
constexpr TextUnderlinePosition operator&(TextUnderlinePosition a, TextUnderlinePosition b) {
  return static_cast<TextUnderlinePosition>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

/// Bitwise OR assignment for \ref TextUnderlinePosition.
constexpr TextUnderlinePosition& operator|=(TextUnderlinePosition& a, TextUnderlinePosition b) {
  a = a | b;
  return a;
}

/// Returns true if any flag in \p flags is set in \p value.
constexpr bool hasFlag(TextUnderlinePosition value, TextUnderlinePosition flags) {
  return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flags)) != 0;
}

/// Print a CSS `text-underline-position` value.
inline std::ostream& operator<<(std::ostream& os, TextUnderlinePosition value) {
  if (value == TextUnderlinePosition::Auto) {
    return os << "auto";
  }
  bool first = true;
  auto emit = [&](TextUnderlinePosition flag, const char* name) {
    if (hasFlag(value, flag)) {
      if (!first) {
        os << ' ';
      }
      os << name;
      first = false;
    }
  };
  emit(TextUnderlinePosition::FromFont, "from-font");
  emit(TextUnderlinePosition::Under, "under");
  emit(TextUnderlinePosition::Left, "left");
  emit(TextUnderlinePosition::Right, "right");
  return os;
}

/// Upper bound on comma-separated entries accepted in a `text-shadow` declaration.
inline constexpr std::size_t kMaximumTextShadows = 64;

/// One CSS `text-shadow` entry: `[ <color>? && <length>{2,3} ]`.
struct TextShadow {
  Lengthd offsetX;                  ///< Horizontal shadow offset.
  Lengthd offsetY;                  ///< Vertical shadow offset.
  Lengthd blurRadius;               ///< Non-negative blur radius (0 produces a sharp shadow).
  std::optional<css::Color> color;  ///< Shadow color, or nullopt for `currentcolor`.
  bool operator==(const TextShadow&) const = default;
};

/// Print a CSS `text-shadow` entry.
inline std::ostream& operator<<(std::ostream& os, const TextShadow& shadow) {
  os << shadow.offsetX << ' ' << shadow.offsetY << ' ' << shadow.blurRadius;
  if (shadow.color.has_value()) {
    os << ' ' << *shadow.color;
  }
  return os;
}

/// Print a list of CSS `text-shadow` entries.
inline std::ostream& operator<<(std::ostream& os, const std::vector<TextShadow>& shadows) {
  os << '[';
  for (std::size_t i = 0; i < shadows.size(); ++i) {
    if (i > 0) {
      os << ", ";
    }
    os << shadows[i];
  }
  return os << ']';
}

/// CSS `text-emphasis-style`: `none | [ [ filled | open ] || <shape> ] | <string>`.
struct TextEmphasisStyle {
  /// Selected emphasis mark mode.
  enum class Kind : uint8_t {
    None,                ///< [DEFAULT] No emphasis marks.
    FilledDot,           ///< `filled dot`.
    OpenDot,             ///< `open dot`.
    FilledCircle,        ///< `filled circle`.
    OpenCircle,          ///< `open circle`.
    FilledDoubleCircle,  ///< `filled double-circle`.
    OpenDoubleCircle,    ///< `open double-circle`.
    FilledTriangle,      ///< `filled triangle`.
    OpenTriangle,        ///< `open triangle`.
    FilledSesame,        ///< `filled sesame`.
    OpenSesame,          ///< `open sesame`.
    FilledAutoShape,     ///< `filled` alone (`circle` horizontally, `sesame` vertically).
    OpenAutoShape,       ///< `open` alone (`circle` horizontally, `sesame` vertically).
    String,              ///< Author-supplied `<string>` mark.
  };
  Kind kind = Kind::None;  ///< Mark kind.
  RcString text;           ///< Mark text when kind is String.
  bool operator==(const TextEmphasisStyle&) const = default;
};

/// Print a CSS `text-emphasis-style` value.
inline std::ostream& operator<<(std::ostream& os, const TextEmphasisStyle& style) {
  switch (style.kind) {
    case TextEmphasisStyle::Kind::None: return os << "none";
    case TextEmphasisStyle::Kind::FilledDot: return os << "filled dot";
    case TextEmphasisStyle::Kind::OpenDot: return os << "open dot";
    case TextEmphasisStyle::Kind::FilledCircle: return os << "filled circle";
    case TextEmphasisStyle::Kind::OpenCircle: return os << "open circle";
    case TextEmphasisStyle::Kind::FilledDoubleCircle: return os << "filled double-circle";
    case TextEmphasisStyle::Kind::OpenDoubleCircle: return os << "open double-circle";
    case TextEmphasisStyle::Kind::FilledTriangle: return os << "filled triangle";
    case TextEmphasisStyle::Kind::OpenTriangle: return os << "open triangle";
    case TextEmphasisStyle::Kind::FilledSesame: return os << "filled sesame";
    case TextEmphasisStyle::Kind::OpenSesame: return os << "open sesame";
    case TextEmphasisStyle::Kind::FilledAutoShape: return os << "filled";
    case TextEmphasisStyle::Kind::OpenAutoShape: return os << "open";
    case TextEmphasisStyle::Kind::String: return os << '"' << style.text << '"';
  }
  UTILS_UNREACHABLE();
}

/// CSS `text-emphasis-position`: `[ over | under ] && [ right | left ]?`.
struct TextEmphasisPosition {
  /// Side in horizontal writing modes.
  enum class Horizontal : uint8_t { Over, Under };
  /// Side in vertical writing modes.
  enum class Vertical : uint8_t { Right, Left };
  Horizontal horizontal = Horizontal::Over;  ///< [DEFAULT] `over`.
  Vertical vertical = Vertical::Right;       ///< [DEFAULT] `right`.
  bool operator==(const TextEmphasisPosition&) const = default;
};

/// Print a CSS `text-emphasis-position` value.
inline std::ostream& operator<<(std::ostream& os, const TextEmphasisPosition& position) {
  os << (position.horizontal == TextEmphasisPosition::Horizontal::Over ? "over" : "under") << ' '
     << (position.vertical == TextEmphasisPosition::Vertical::Right ? "right" : "left");
  return os;
}

}  // namespace donner::svg
