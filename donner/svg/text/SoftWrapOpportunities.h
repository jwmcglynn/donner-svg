#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <vector>

#include "donner/svg/components/text/ComputedTextComponent.h"

namespace donner::svg {

/**
 * The characters of computed text that may start a new line when the text wraps.
 *
 * Opportunities follow the default Unicode line breaking algorithm over the text of all rendered
 * spans, so a span boundary neither adds nor removes one. A line may also start after any space,
 * even with punctuation, and between two letters of a script that needs a dictionary to find words.
 * The text is analyzed after `text-transform`. A line never starts inside a typographic character
 * unit. Each run of spans on a path separates the text before it from the text after it.
 *
 * `white-space` is not applied: a caller must still check that the text around an opportunity may
 * wrap.
 *
 * @see https://www.w3.org/TR/css-text-3/#line-breaking
 */
class SoftWrapOpportunities {
public:
  /// Creates an analysis without opportunities, for text that does not wrap.
  SoftWrapOpportunities() = default;

  /// Analyzes the spans of \p text.
  explicit SoftWrapOpportunities(const components::ComputedTextComponent& text);

  /**
   * Whether a line may start with a character.
   *
   * @param span Index of the span that holds the character.
   * @param byte Offset of the character in the untransformed text of the span.
   */
  bool allowsBreakBefore(std::size_t span, std::size_t byte) const;

private:
  /// Ascending byte offsets for each span.
  std::vector<std::vector<std::uint32_t>> offsetsBySpan_;
};

}  // namespace donner::svg
