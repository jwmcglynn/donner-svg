#pragma once
/// @file

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/Utils.h"

namespace donner {

/**
 * Decode a URL-encoded string into a byte array, translating `%XX` sequences into the corresponding
 * byte value.
 *
 * @see https://url.spec.whatwg.org/#percent-encoded-bytes
 *
 * @param urlEncodedString The URL-encoded string to decode.
 * @return A vector of decoded byte values.
 */
std::vector<uint8_t> UrlDecode(std::string_view urlEncodedString);

/// Characters that the URL parser percent-encodes in a query, in addition to control characters and
/// those that are not ASCII. See https://url.spec.whatwg.org/#query-percent-encode-set.
inline constexpr std::string_view kUrlQueryEncodeSet = " \"#<>";

/// Same as \ref kUrlQueryEncodeSet, for a path. See
/// https://url.spec.whatwg.org/#path-percent-encode-set.
inline constexpr std::string_view kUrlPathEncodeSet = " \"#<>?^`{}";

/// Whether \p c is in \p encodeSet, a control character, or not ASCII.
constexpr bool IsPercentEncoded(char c, std::string_view encodeSet) {
  const auto byte = static_cast<unsigned char>(c);
  return byte < 0x20 || byte > 0x7E || encodeSet.find(c) != std::string_view::npos;
}

/// Get `%XX` for \p c.
constexpr std::array<char, 3> PercentEncode(char c) {
  constexpr std::string_view kHexDigits = "0123456789ABCDEF";
  const auto byte = static_cast<unsigned char>(c);
  return {'%', kHexDigits[byte >> 4], kHexDigits[byte & 0xF]};
}

/**
 * Append \p text to \p result, with each byte percent-encoded for which \ref IsPercentEncoded is
 * true.
 *
 * @param[in,out] result Text to append to.
 * @param text Text to encode. A `%` in it stays as it is, unless it is in \p encodeSet.
 * @param encodeSet Characters to encode, such as \ref kUrlPathEncodeSet.
 */
void AppendPercentEncoded(std::string& result, std::string_view text, std::string_view encodeSet);

/**
 * Take the scheme and the `:` after it from the start of a URL.
 *
 * @param[in,out] rest The URL. If it has no scheme, it does not change.
 * @return The scheme as authored, or `std::nullopt` if there is none.
 */
std::optional<std::string_view> SplitUrlScheme(std::string_view& rest);

/**
 * Remove the text from the first \p delimiter on from the end of a URL.
 *
 * @param[in,out] rest The URL.
 * @param delimiter The delimiter, such as `#`.
 * @return The text after the delimiter, or `std::nullopt` if there is none.
 */
std::optional<std::string_view> SplitUrlAt(std::string_view& rest, char delimiter);

/**
 * Percent-encode the parts of \p text that would change when it is written as the fragment of a URL
 * and read back with \ref StripUrlWhitespace and \ref UrlDecode: a `%` before two hexadecimal
 * digits, control characters, and a space at the end.
 *
 * @param text Decoded fragment, without a leading `#`.
 * @return The fragment to write. It equals \p text if nothing needs encoding.
 */
std::string EncodeUrlFragment(std::string_view text);

/// Whether the URL parser drops \p c at the ends of a URL. False for NUL, see
/// \ref StripUrlWhitespace.
constexpr bool IsStrippedAtUrlEnds(char c) {
  return c != '\0' && static_cast<unsigned char>(c) <= 0x20;
}

/**
 * Remove the characters that the URL parser drops before it reads a URL: control characters and
 * spaces at both ends, and tabs and newlines anywhere.
 *
 * Two inputs are kept so that later checks still see them: a NUL is never removed, and the payload
 * of a `data:` URL keeps its tabs and newlines.
 *
 * @see https://url.spec.whatwg.org/#concept-basic-url-parser
 *
 * @param url The URL as authored.
 * @return The URL to classify, load or look up. Applying the function again changes nothing.
 */
RcString StripUrlWhitespace(const RcString& url);

/**
 * Like \ref StripUrlWhitespace, without copying a URL that has nothing to remove inside.
 *
 * @param url The URL as authored.
 * @param storage Holds the result if characters inside \p url were removed, and is empty otherwise.
 * @return The URL without the removed characters, as a view of \p url or of all of \p storage.
 */
std::string_view StripUrlWhitespace(std::string_view url UTILS_LIFETIME_BOUND,
                                    std::string& storage UTILS_LIFETIME_BOUND);

}  // namespace donner
