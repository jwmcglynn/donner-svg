#pragma once
/// @file

#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Length.h"
#include "donner/css/Color.h"

namespace donner::svg::components {

/// Whether a CSS scalar stack needs the final instance's parent cascade.
/// @param attribute Presentation property name.
/// @return True for the supported opacity and miter-limit scalar properties.
bool IsContextualScalarAttribute(std::string_view attribute);

/// Whether a paint/color stack needs the final instance's cascade.
/// @param attribute Presentation property name.
bool IsContextualPaintAttribute(std::string_view attribute);

/// Whether \p attribute holds a color or a paint, so that names such as `red` are colors in it.
/// @param attribute Animated attribute or property name.
bool IsColorAttribute(std::string_view attribute);

/// Serialize an escaped, quoted CSS URL within the animation output envelope.
/// @param href Raw URL. The caller admits copying/escaping work before calling.
/// @return Owned CSS representation, or nullopt when it exceeds the output envelope.
std::optional<std::string> SerializeAnimationUrl(std::string_view href);

/// Tracks whether any animation resolved a font-metric unit (`ch`, `ex`, `cap`, `ic`, `lh`, `rlh`)
/// before `FontMetricsProvider` was installed on the registry.
struct AnimationFallbackFontMetricsState {
  bool used = false;  ///< True if fallback font metrics were used for a font-metric unit.
};

/// Context required to resolve relative units and currentColor for an animated value.
struct AnimationValueContext {
  Box2d viewBox{{0, 0}, {300, 150}};  ///< Current SVG viewport in user units.
  bool angleValue = false;            ///< Marker orientation operands use SVG angle units.
  bool referenceValue = false;        ///< References are discrete and non-additive.
  /// Zero accepts general values; otherwise only this many dimensionless operands are allowed.
  std::size_t maximumNumbers = 0;
  /// Keep the first \ref maximumNumbers operands of a longer list, without reading the rest,
  /// instead of rejecting it. Filter number lists use one more than their structural limit, so a
  /// longer list stays over the limit and fails closed like the authored value.
  bool keepLeadingNumbers = false;
  bool percentageNumbers =
      false;  ///< Percentages represent fractions of one, not viewport lengths.
  bool preserveCalcPercentage = false;  ///< Keep mixed length/percentage interpolation as `calc()`.
  bool numberPair = false;    ///< Repeat one coordinate for number-optional-number values.
  bool integerValue = false;  ///< Round interpolated numeric values to the nearest integer.
  /// Integer values above this stay unrounded, so a value over an integer limit stays over it
  /// instead of rounding down to the limit.
  double maximumInteger = std::numeric_limits<double>::infinity();
  /// Operands may be colors, which are blended. Otherwise a name such as `red` is a keyword, or a
  /// font family.
  bool colorValue = false;
  bool linearRgb = false;  ///< Interpolate colors in linear-light RGB when requested.
  /// Map mixed-unit filter lengths to user-space pixels while keeping additive offsets origin-free.
  bool mappedLengths = false;
  /// Emit `px` instead of unitless numbers when mixed-unit lengths resolve to pixels, for CSS-only
  /// properties whose parsers reject nonzero unitless lengths (such as `mask-size` and
  /// `mask-position`).
  bool emitPxForMixedLengths = false;
  /// Treat unitless `<number>` operands as incompatible with `<length>`/`<percentage>` operands so
  /// properties like `line-height` step discretely instead of treating numbers as pixels.
  bool distinguishUnitlessNumberAndLength = false;
  /// Preserve top-level comma layer separators and require matching per-layer structure for CSS
  /// comma-separated layer lists (such as `mask-size` and `mask-position`).
  bool preserveCommaLayers = false;
  /// Interpolate `text-shadow` lists across offsets, blur radius, and color.
  bool textShadowValue = false;
  bool lengthValuesAreOffsets = false;  ///< Sample operands are displacements, not positions.
  double unitlessScale = 1;             ///< User units represented by one unitless coordinate.
  double unitlessOrigin = 0;            ///< Origin added only to unitless positions.
  double percentageOrigin = 0;          ///< Origin added only to percentage positions.
  FontMetrics fontMetrics;              ///< Font and viewport unit metrics.
  /// Combine a font-relative length with one in another unit to a `calc()` sum, which the reader of
  /// the value converts with the font of each element. Otherwise it is converted while sampling,
  /// with the font size only.
  bool keepFontUnits = false;
  /// Set when a font-metric unit is resolved while `FontMetricsProvider` is absent.
  bool* usedFallbackFontMetrics = nullptr;
  Lengthd::Extent extent = Lengthd::Extent::Mixed;  ///< Percentage reference axis.
  /// Length of 100% in user units, if percentages do not refer to the viewport.
  std::optional<double> percentageBasis;
  css::RGBA currentColor = css::RGBA::RGB(0, 0, 0);  ///< Resolved currentColor.
  /// Used color scheme of the target, which selects the values of system colors.
  css::ColorScheme colorScheme = css::ColorScheme::Light;
};

/// Parse a finite length list within the animation numeric-value limit. It is split like the CSS
/// lists of attributes, and a number that is too large becomes the largest one.
/// @param input SVG comma/space-separated lengths, with optional units.
/// @return Parsed values, or nullopt for an empty, malformed, or excessive list.
std::optional<std::vector<Lengthd>> ParseAnimationLengths(std::string_view input);

/// Parse an operand's length list within \p context's numeric limit.
/// @param input SVG comma/space-separated lengths, with optional units.
/// @param context When it keeps leading numbers, at most its maximum count of a longer list is
///   read and returned. For attributes that take plain numbers, a number that is too large
///   rejects the list, as in the attribute.
/// @return Parsed values, or nullopt for an empty, malformed, or rejected list.
std::optional<std::vector<Lengthd>> ParseAnimationOperandLengths(
    std::string_view input, const AnimationValueContext& context);

/// Parse the coordinate pair of an `<animateMotion>` value, such as `10mm,20mm`. A percentage
/// refers to the width of the viewport for the first coordinate and to its height for the second.
/// @param input Two lengths, with optional units. @param context Target that the lengths refer to.
/// @return Point in user units, or nullopt for anything but two finite lengths.
std::optional<Vector2d> ParseAnimationCoordinatePair(std::string_view input,
                                                     const AnimationValueContext& context);

/// Validate a source operand against the target's numeric grammar before interpolation.
/// @param input Authored or underlying operand. @param context Target numeric restrictions.
/// @return Whether the operand is valid, or the context accepts general values.
bool ValidAnimationNumericOperand(std::string_view input, const AnimationValueContext& context);

/// Parse one animated length, including axis-appropriate refX/refY reference keywords.
/// @param attribute Animated field name. @param value Sampled value.
/// @return One finite length, or nullopt for an invalid field value.
std::optional<Lengthd> ParseAnimationLength(std::string_view attribute, std::string_view value);

/// Whether \p attribute allows no negative length or number.
bool AnimationValueIsNonNegative(std::string_view attribute);

/// Raise the negative entries of a combined value to zero, if \p attribute allows no negative
/// value. See https://www.w3.org/TR/css-values-4/#combining-range.
/// @param attribute Animated field name. @param value Result of all animation layers.
/// @return The value within its range. Other values, such as keywords, are returned as they are.
std::string ClampCombinedAnimationValue(std::string_view attribute, std::string value);

/// Whether \p input can be parsed as a list of lengths and `calc()` sums/differences for symbolic
/// font-unit combination.
bool CanParseAnimationLengthSum(std::string_view input);

/** Combine compatible numeric or length-list values, or colors if \p context allows them, with
 * linear weights.
 * @param first First value.
 * @param second Second value.
 * @param firstWeight Multiplier of the first value.
 * @param secondWeight Multiplier of the second value.
 * @param context Relative unit and color context.
 * @param secondIsOffset Treat the second length operand as an additive displacement.
 * @return Serialized result, or nullopt for incompatible/discrete values.
 */
std::optional<std::string> CombineAnimationValues(std::string_view first, std::string_view second,
                                                  double firstWeight, double secondWeight,
                                                  const AnimationValueContext& context,
                                                  bool secondIsOffset = false);

/** Compute the paced distance between compatible values.
 * @param first First value.
 * @param second Second value.
 * @param context Relative unit and color context.
 * @return Distance, or nullopt when no distance function is defined.
 */
std::optional<double> AnimationValueDistance(std::string_view first, std::string_view second,
                                             const AnimationValueContext& context);

}  // namespace donner::svg::components
