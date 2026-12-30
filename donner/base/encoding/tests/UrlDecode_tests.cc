#include "donner/base/encoding/UrlDecode.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace donner {

using testing::ElementsAre;

TEST(UrlDecode, EmptyString) {
  EXPECT_THAT(UrlDecode(""), std::vector<uint8_t>{});
}

TEST(UrlDecode, NoPercentEncoding) {
  // No percent signs: output is identical to input.
  EXPECT_THAT(UrlDecode("Hello"), ElementsAre('H', 'e', 'l', 'l', 'o'));
}

TEST(UrlDecode, ValidPercentEncoding) {
  // "%20" is valid and decodes to a space.
  EXPECT_THAT(UrlDecode("Hello%20World"),
              ElementsAre('H', 'e', 'l', 'l', 'o', ' ', 'W', 'o', 'r', 'l', 'd'));
}

TEST(UrlDecode, TrailingPercent) {
  // A '%' with no following characters remains literal.
  EXPECT_THAT(UrlDecode("abc%"), ElementsAre('a', 'b', 'c', '%'));
}

TEST(UrlDecode, PercentWithSingleFollowingChar) {
  // A '%' followed by only one character is not a valid sequence.
  EXPECT_THAT(UrlDecode("abc%4"), ElementsAre('a', 'b', 'c', '%', '4'));
}

TEST(UrlDecode, InvalidPercentEncoding) {
  // Here, "%2X" is invalid because 'X' is not a valid hex digit.
  // The '%' is not decoded but copied verbatim.
  EXPECT_THAT(UrlDecode("Hello%2X"), ElementsAre('H', 'e', 'l', 'l', 'o', '%', '2', 'X'));
}

TEST(UrlDecode, MultiplePercentSequences) {
  // "%25" is valid and decodes to '%'.
  EXPECT_THAT(UrlDecode("100%25 sure"), ElementsAre('1', '0', '0', 0x25, ' ', 's', 'u', 'r', 'e'));
}

TEST(UrlDecode, MixedValidInvalidPercentSequences) {
  // In "A%41B%G1C":
  //   - "%41" is valid and decodes to 'A'
  //   - "%G1" is invalid because 'G' is not a valid hex digit,
  //     so '%' is copied literally along with 'G' and '1'.
  EXPECT_THAT(UrlDecode("A%41B%G1C"), ElementsAre('A', 'A', 'B', '%', 'G', '1', 'C'));
}

TEST(UrlDecode, UTF8PercentDecoding) {
  // "caf%C3%A9" should decode to the bytes for "caf" followed by 0xC3, 0xA9,
  // which is the UTF-8 encoding for 'é'.
  EXPECT_THAT(UrlDecode("caf%C3%a9"),
              ElementsAre('c', 'a', 'f', static_cast<uint8_t>(0xC3), static_cast<uint8_t>(0xA9)));
}

TEST(UrlDecode, PlusSignRemainsUnchanged) {
  // Plus signs are not converted to spaces in this decoder.
  EXPECT_THAT(UrlDecode("Hello+World"),
              ElementsAre('H', 'e', 'l', 'l', 'o', '+', 'W', 'o', 'r', 'l', 'd'));
}

TEST(StripUrlWhitespace, RemovesControlsAndSpacesAtTheEnds) {
  EXPECT_EQ(StripUrlWhitespace("#a"), "#a");
  EXPECT_EQ(StripUrlWhitespace(" \t\r\n\f\x01#a \x1F"), "#a");
  EXPECT_EQ(StripUrlWhitespace("# a b"), "# a b");
  EXPECT_EQ(StripUrlWhitespace(""), "");
  EXPECT_EQ(StripUrlWhitespace(" \n "), "");
}

TEST(StripUrlWhitespace, RemovesTabsAndNewlinesInside) {
  EXPECT_EQ(StripUrlWhitespace(" fi\tle\r\n.svg#a b "), "file.svg#a b");
  EXPECT_EQ(StripUrlWhitespace("da\nta:,a"), "data:,a");
}

TEST(StripUrlWhitespace, ViewsTheUrlUnlessCharactersInsideAreRemoved) {
  std::string storage = "old";
  const std::string_view data = " data:,a\nb ";
  EXPECT_EQ(StripUrlWhitespace(data, storage).data(), data.data() + 1);
  EXPECT_EQ(storage, "");

  EXPECT_EQ(StripUrlWhitespace(" a\nb ", storage), "ab");
  EXPECT_EQ(storage, "ab");
}

TEST(EncodeUrlFragment, KeepsTextThatReadsBackUnchanged) {
  for (const std::string_view text : {"", "a", "a b", "50%", "a%zz", "%4", "\xC3\xA9", "a#b"}) {
    EXPECT_EQ(EncodeUrlFragment(text), text);
  }
}

TEST(EncodeUrlFragment, EncodesWhatDecodingOrStrippingWouldChange) {
  EXPECT_EQ(EncodeUrlFragment("a%20b"), "a%2520b");
  EXPECT_EQ(EncodeUrlFragment("%%41"), "%%2541");
  EXPECT_EQ(EncodeUrlFragment("a\tb"), "a%09b");
  EXPECT_EQ(EncodeUrlFragment("a  "), "a %20");
}

TEST(StripUrlWhitespace, KeepsNulAndDataPayload) {
  const RcString withNul(std::string_view(" a\0 ", 4));
  EXPECT_EQ(StripUrlWhitespace(withNul), RcString(std::string_view("a\0", 2)));
  EXPECT_EQ(StripUrlWhitespace(" data:,a\n\tb "), "data:,a\n\tb");
}

TEST(AppendPercentEncoded, EncodesTheSetControlCharactersAndNonAscii) {
  std::string result = "a";
  AppendPercentEncoded(result, "b c%20\x7F\n\xC3\xA9?^", kUrlQueryEncodeSet);
  EXPECT_EQ(result, "ab%20c%20%7F%0A%C3%A9?^");
  result.clear();
  AppendPercentEncoded(result, "a/b?^", kUrlPathEncodeSet);
  EXPECT_EQ(result, "a/b%3F%5E");
}

TEST(SplitUrlScheme, TakesOnlyAValidScheme) {
  std::string_view rest = "Ab+1.-:c:d";
  EXPECT_EQ(SplitUrlScheme(rest), "Ab+1.-");
  EXPECT_EQ(rest, "c:d");
  for (const std::string_view url : {"", ":a", "1a:b", "a/b:c", "a", "\xC3\xA9:a"}) {
    rest = url;
    EXPECT_EQ(SplitUrlScheme(rest), std::nullopt) << url;
    EXPECT_EQ(rest, url);
  }
}

TEST(SplitUrlAt, SplitsAtTheFirstDelimiter) {
  std::string_view rest = "a#b#c";
  EXPECT_EQ(SplitUrlAt(rest, '#'), "b#c");
  EXPECT_EQ(rest, "a");
  EXPECT_EQ(SplitUrlAt(rest, '#'), std::nullopt);
  EXPECT_EQ(rest, "a");
}

}  // namespace donner
