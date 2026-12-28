#pragma once
/// @file

#include <string_view>
#include <vector>

namespace donner::svg {

/**
 * Finds the line break opportunities of a paragraph with the default Unicode 17.0.0 line breaking
 * algorithm (UAX #14 revision 55).
 *
 * The result uses the default classes without tailoring. Scripts whose breaks need a dictionary,
 * such as Thai, Lao, Khmer and Myanmar, resolve to alphabetic letters as rule LB1 recommends, so
 * they break only next to spaces and punctuation. Hyphenation and language-specific strictness are
 * not applied.
 *
 * @param text Paragraph in logical order, including any explicit formatting characters.
 * @return One value per codepoint of \p text: whether a line may start with that codepoint. The
 *   first value is always false. A codepoint after a mandatory break is reported as an opportunity.
 * @see https://www.unicode.org/reports/tr14/tr14-55.html
 */
std::vector<bool> LineBreakOpportunities(std::u32string_view text);

/**
 * Finds the boundaries between letters of scripts that need a dictionary to find words, such as
 * Thai, Lao, Khmer and Myanmar.
 *
 * Combining marks belong to the letter before them. A boundary may still lie inside a grapheme
 * cluster, for example before the second consonant of a stacked pair.
 *
 * @param text Paragraph in logical order.
 * @return One value per codepoint of \p text: whether it is such a letter and follows another one.
 */
std::vector<bool> DictionaryScriptOpportunities(std::u32string_view text);

/**
 * Whether no line may start with \p codepoint, even after a space. This holds for mandatory breaks,
 * U+200B ZERO WIDTH SPACE and word joiners (UAX #14 rules LB6, LB7 and LB11).
 */
bool NeverStartsLine(char32_t codepoint);

}  // namespace donner::svg
