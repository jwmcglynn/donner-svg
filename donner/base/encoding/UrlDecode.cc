#include "donner/base/encoding/UrlDecode.h"

#include <algorithm>

#include "donner/base/StringUtils.h"

namespace donner {

namespace {

/// Check if a character is a valid hexadecimal digit.
bool IsHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

/// Convert a hexadecimal digit to its numeric value. \p c must pass `IsHexDigit`.
uint8_t HexValue(char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<uint8_t>(c - '0');
  } else if (c >= 'A' && c <= 'F') {
    return static_cast<uint8_t>(c - 'A' + 10);
  } else {
    return static_cast<uint8_t>(c - 'a' + 10);
  }
}

bool IsSchemeChar(char ch) {
  return StringUtils::IsAsciiAlnum(ch) || ch == '+' || ch == '-' || ch == '.';
}

}  // namespace

std::vector<uint8_t> UrlDecode(std::string_view urlEncodedString) {
  std::vector<uint8_t> decodedData;
  decodedData.reserve(urlEncodedString.size());

  for (size_t i = 0; i < urlEncodedString.size(); ++i) {
    const char byte = urlEncodedString[i];

    if (byte != '%') {
      decodedData.push_back(static_cast<uint8_t>(byte));
    } else {
      if (i + 2 < urlEncodedString.size() && IsHexDigit(urlEncodedString[i + 1]) &&
          IsHexDigit(urlEncodedString[i + 2])) {
        const uint8_t highNibble = HexValue(urlEncodedString[i + 1]);
        const uint8_t lowNibble = HexValue(urlEncodedString[i + 2]);
        const uint8_t decodedByte = static_cast<uint8_t>((highNibble << 4) | lowNibble);
        decodedData.push_back(decodedByte);
        i += 2;
      } else {
        // SPEC: URL Standard, section 1.3 (Percent-encoded bytes): a '%' without two hexadecimal
        // digits after it is not an error and is kept.
        decodedData.push_back(static_cast<uint8_t>('%'));
      }
    }
  }

  return decodedData;
}

void AppendPercentEncoded(std::string& result, std::string_view text, std::string_view encodeSet) {
  for (const char c : text) {
    if (IsPercentEncoded(c, encodeSet)) {
      const std::array<char, 3> escape = PercentEncode(c);
      result.append(escape.data(), escape.size());
    } else {
      result += c;
    }
  }
}

std::optional<std::string_view> SplitUrlScheme(std::string_view& rest) {
  const size_t colon = rest.find(':');
  if (colon == std::string_view::npos || colon == 0) {
    return std::nullopt;
  }
  const std::string_view scheme = rest.substr(0, colon);
  if (!StringUtils::IsAsciiAlpha(scheme.front()) || !std::ranges::all_of(scheme, IsSchemeChar)) {
    return std::nullopt;
  }
  rest.remove_prefix(colon + 1);
  return scheme;
}

std::optional<std::string_view> SplitUrlAt(std::string_view& rest, char delimiter) {
  const size_t position = rest.find(delimiter);
  if (position == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view component = rest.substr(position + 1);
  rest = rest.substr(0, position);
  return component;
}

std::string EncodeUrlFragment(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const auto byte = static_cast<unsigned char>(text[i]);
    const bool startsEscape =
        byte == '%' && i + 2 < text.size() && IsHexDigit(text[i + 1]) && IsHexDigit(text[i + 2]);
    const bool isDropped = byte < 0x20 || (byte == ' ' && i + 1 == text.size());
    if (startsEscape || isDropped) {
      const std::array<char, 3> escape = PercentEncode(text[i]);
      result.append(escape.data(), escape.size());
    } else {
      result += text[i];
    }
  }
  return result;
}

std::string_view StripUrlWhitespace(std::string_view url, std::string& storage) {
  storage.clear();
  const auto first = std::find_if_not(url.begin(), url.end(), IsStrippedAtUrlEnds);
  if (first == url.end()) {
    return {};
  }
  const auto last = std::find_if_not(url.rbegin(), url.rend(), IsStrippedAtUrlEnds).base();

  const std::string_view trimmed =
      url.substr(static_cast<size_t>(first - url.begin()), static_cast<size_t>(last - first));
  const auto isTabOrNewline = [](char c) { return c == '\t' || c == '\n' || c == '\r'; };
  if (trimmed.starts_with("data:") || std::ranges::none_of(trimmed, isTabOrNewline)) {
    return trimmed;
  }

  storage.reserve(trimmed.size());
  for (const char c : trimmed) {
    if (!isTabOrNewline(c)) {
      storage += c;
    }
  }
  return storage;
}

RcString StripUrlWhitespace(const RcString& url) {
  const std::string_view authored(url);
  std::string storage;
  const std::string_view stripped = StripUrlWhitespace(authored, storage);
  if (stripped.empty() || !storage.empty()) {
    return RcString(stripped);
  }
  return url.substr(static_cast<size_t>(stripped.data() - authored.data()), stripped.size());
}

}  // namespace donner
