#include "donner/base/parser/Url.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <system_error>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/encoding/UrlDecode.h"

namespace donner::parser {

namespace {

/// A scheme that the URL Standard calls special.
struct SpecialScheme {
  std::string_view name;
  std::optional<std::uint16_t> defaultPort;
};

constexpr std::array<SpecialScheme, 6> kSpecialSchemes = {{
    {"file", std::nullopt},
    {"ftp", 21},
    {"http", 80},
    {"https", 443},
    {"ws", 80},
    {"wss", 443},
}};

constexpr std::string_view kSpecialQueryEncodeSet = " \"#<>'";
constexpr std::string_view kFragmentEncodeSet = " \"<>`";
constexpr std::string_view kUserInfoEncodeSet = " \"#<>?^`{}/:;=@[\\]|";
constexpr std::string_view kForbiddenHostCharacters("\0\t\n\r #/:<>?@[\\]^|", 17);

const SpecialScheme* FindSpecialScheme(std::string_view scheme) {
  const auto it = std::ranges::find(kSpecialSchemes, scheme, &SpecialScheme::name);
  return it != kSpecialSchemes.end() ? &*it : nullptr;
}

std::string Encode(std::string_view text, std::string_view encodeSet) {
  std::string result;
  result.reserve(text.size());
  AppendPercentEncoded(result, text, encodeSet);
  return result;
}

std::string RemoveTabsAndNewlines(std::string_view text) {
  std::string result(text);
  std::erase_if(result, [](char c) { return c == '\t' || c == '\n' || c == '\r'; });
  return result;
}

std::string_view TrimControlsAndSpaces(std::string_view text) {
  const auto isTrimmed = [](char c) { return static_cast<unsigned char>(c) <= 0x20; };
  while (!text.empty() && isTrimmed(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && isTrimmed(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

/// Whether \p text is a Windows drive letter, such as `C:` or `C|`.
bool IsDriveLetter(std::string_view text) {
  return text.size() == 2 && StringUtils::IsAsciiAlpha(text[0]) &&
         (text[1] == ':' || text[1] == '|');
}

bool StartsWithDriveLetter(std::string_view text) {
  return IsDriveLetter(text.substr(0, 2)) &&
         (text.size() == 2 || text[2] == '/' || text[2] == '\\');
}

/// Whether the first segment of \p path is a drive letter in the form in which it is stored.
bool PathStartsWithDriveLetter(std::string_view path) {
  return path.size() >= 3 && IsDriveLetter(path.substr(1, 2)) && path[2] == ':' &&
         (path.size() == 3 || path[3] == '/');
}

/// Get the number of dots in a segment that is `.` or `..`, or 0. A dot can be written as `%2e`.
int CountDots(std::string_view segment) {
  int dots = 0;
  while (!segment.empty()) {
    if (segment.front() == '.') {
      segment.remove_prefix(1);
    } else if (StringUtils::StartsWith<StringComparison::IgnoreCase>(segment,
                                                                     std::string_view("%2e"))) {
      segment.remove_prefix(3);
    } else {
      return 0;
    }
    if (++dots > 2) {
      return 0;
    }
  }
  return dots;
}

/// Get the value of a digit up to `f`, or `std::nullopt`.
std::optional<std::uint32_t> DigitValue(char c, std::uint32_t radix) {
  std::uint32_t value = radix;
  if (StringUtils::IsAsciiDigit(c)) {
    value = static_cast<std::uint32_t>(c - '0');
  } else if (c >= 'a' && c <= 'f') {
    value = static_cast<std::uint32_t>(c - 'a') + 10;
  } else if (c >= 'A' && c <= 'F') {
    value = static_cast<std::uint32_t>(c - 'A') + 10;
  }
  return value < radix ? std::make_optional(value) : std::nullopt;
}

/// Parse a part of an IPv4 address, which can be octal or hexadecimal. A value that does not fit 32
/// bits becomes one that does not fit either.
std::optional<std::uint64_t> ParseIpv4Number(std::string_view text) {
  constexpr std::uint64_t kTooLarge = std::uint64_t(1) << 32;
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint32_t radix = 10;
  if (text.starts_with("0x") || text.starts_with("0X")) {
    text.remove_prefix(2);
    radix = 16;
  } else if (text.size() >= 2 && text.front() == '0') {
    text.remove_prefix(1);
    radix = 8;
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    const std::optional<std::uint32_t> digit = DigitValue(c, radix);
    if (!digit) {
      return std::nullopt;
    }
    value = std::min(value * radix + *digit, kTooLarge);
  }
  return value;
}

/// Get the text after the last dot of a domain, not counting a dot at its end.
std::string_view LastLabel(std::string_view domain) {
  if (domain.ends_with('.')) {
    domain.remove_suffix(1);
  }
  return domain.substr(domain.rfind('.') + 1);
}

// SPEC: https://url.spec.whatwg.org/#ends-in-a-number-checker
bool EndsInNumber(std::string_view domain) {
  const std::string_view last = LastLabel(domain);
  return !last.empty() && (std::ranges::all_of(last, &StringUtils::IsAsciiDigit) ||
                           ParseIpv4Number(last).has_value());
}

// SPEC: https://url.spec.whatwg.org/#concept-ipv4-parser and #concept-ipv4-serializer
std::optional<std::string> ParseIpv4(std::string_view text) {
  if (text.ends_with('.')) {
    text.remove_suffix(1);
  }
  std::uint32_t address = 0;
  int bitsLeft = 32;
  while (const std::optional<std::string_view> rest = SplitUrlAt(text, '.')) {
    const std::optional<std::uint64_t> number = ParseIpv4Number(text);
    bitsLeft -= 8;
    if (!number || *number > 0xFF || bitsLeft == 0) {
      return std::nullopt;
    }
    address |= static_cast<std::uint32_t>(*number) << bitsLeft;
    text = *rest;
  }
  const std::optional<std::uint64_t> last = ParseIpv4Number(text);
  if (!last || (*last >> bitsLeft) != 0) {
    return std::nullopt;
  }
  address |= static_cast<std::uint32_t>(*last);
  std::string result;
  for (int shift = 24; shift >= 0; shift -= 8) {
    result += std::to_string((address >> shift) & 0xFF);
    if (shift > 0) {
      result += '.';
    }
  }
  return result;
}

using Ipv6Pieces = std::array<std::uint16_t, 8>;

/// Parse the IPv4 address at the end of an IPv6 address, which has four decimal numbers.
std::optional<std::uint32_t> ParseIpv4InIpv6(std::string_view text) {
  std::uint32_t address = 0;
  for (int i = 0; i < 4; ++i) {
    const std::optional<std::string_view> rest = SplitUrlAt(text, '.');
    if (rest.has_value() != (i < 3) || text.empty() || text.size() > 3 ||
        (text.size() > 1 && text.front() == '0') ||
        !std::ranges::all_of(text, &StringUtils::IsAsciiDigit)) {
      return std::nullopt;
    }
    const std::uint64_t number = ParseIpv4Number(text).value_or(256);
    if (number > 0xFF) {
      return std::nullopt;
    }
    address = address << 8 | static_cast<std::uint32_t>(number);
    text = rest.value_or("");
  }
  return address;
}

/// Take up to four hexadecimal digits from the start of \p rest.
std::uint16_t TakeIpv6Piece(std::string_view& rest) {
  std::uint32_t value = 0;
  for (int i = 0; i < 4 && !rest.empty(); ++i) {
    const std::optional<std::uint32_t> digit = DigitValue(rest.front(), 16);
    if (!digit) {
      break;
    }
    value = value << 4 | *digit;
    rest.remove_prefix(1);
  }
  return static_cast<std::uint16_t>(value);
}

/// The numbers of an IPv6 address while it is parsed.
struct Ipv6Parser {
  Ipv6Pieces pieces = {};             ///< The numbers.
  std::size_t count = 0;              ///< How many there are.
  std::optional<std::size_t> gapEnd;  ///< Index of the number after `::`.

  /// Add a number. Returns false if there are too many.
  bool add(std::uint16_t piece) {
    if (count == pieces.size()) {
      return false;
    }
    pieces[count++] = piece;
    return true;
  }

  /// Add the zero that `::` stands for at least. Returns false if there is another `::`.
  bool addGap() {
    if (gapEnd || !add(0)) {
      return false;
    }
    gapEnd = count;
    return true;
  }

  /// Take one number or the second colon of `::` from the start of \p rest.
  bool takeNext(std::string_view& rest) {
    if (rest.front() == ':') {
      rest.remove_prefix(1);
      return addGap();
    }
    const std::string_view start = rest;
    const std::uint16_t piece = TakeIpv6Piece(rest);
    if (rest.starts_with('.')) {
      const std::optional<std::uint32_t> address = ParseIpv4InIpv6(start);
      rest = {};
      return address && add(static_cast<std::uint16_t>(*address >> 16)) &&
             add(static_cast<std::uint16_t>(*address & 0xFFFF));
    }
    if (!rest.empty()) {
      if (rest.front() != ':' || rest.size() == 1) {
        return false;
      }
      rest.remove_prefix(1);
    }
    return add(piece);
  }

  /// Fill the gap with zeros. Returns false if there are not enough numbers.
  bool finish() {
    if (gapEnd) {
      std::rotate(pieces.begin() + static_cast<std::ptrdiff_t>(*gapEnd),
                  pieces.begin() + static_cast<std::ptrdiff_t>(count), pieces.end());
      return true;
    }
    return count == pieces.size();
  }
};

// SPEC: https://url.spec.whatwg.org/#concept-ipv6-parser
std::optional<Ipv6Pieces> ParseIpv6(std::string_view text) {
  Ipv6Parser parser;
  if (text.starts_with(':')) {
    if (!text.starts_with("::") || !parser.addGap()) {
      return std::nullopt;
    }
    text.remove_prefix(2);
  }
  while (!text.empty()) {
    if (!parser.takeNext(text)) {
      return std::nullopt;
    }
  }
  return parser.finish() ? std::make_optional(parser.pieces) : std::nullopt;
}

// SPEC: https://url.spec.whatwg.org/#concept-ipv6-serializer
std::string WriteIpv6(const Ipv6Pieces& pieces) {
  std::size_t gapStart = pieces.size();
  std::size_t gapSize = 1;
  for (std::size_t start = 0; start < pieces.size(); ++start) {
    std::size_t end = start;
    while (end < pieces.size() && pieces[end] == 0) {
      ++end;
    }
    if (end - start > gapSize) {
      gapStart = start;
      gapSize = end - start;
    }
  }
  std::string result = "[";
  for (std::size_t i = 0; i < pieces.size();) {
    if (i == gapStart) {
      result += i == 0 ? "::" : ":";
      i += gapSize;
      continue;
    }
    std::array<char, 4> digits = {};
    const auto [end, error] =
        std::to_chars(digits.data(), digits.data() + digits.size(), pieces[i], 16);
    result.append(digits.data(), end);
    if (++i < pieces.size()) {
      result += ':';
    }
  }
  return result + ']';
}

// SPEC: https://url.spec.whatwg.org/#forbidden-domain-code-point
bool IsForbiddenInDomain(char c) {
  const auto byte = static_cast<unsigned char>(c);
  return byte <= 0x20 || byte >= 0x7F || c == '%' ||
         kForbiddenHostCharacters.find(c) != std::string_view::npos;
}

/// Parse a host and write it in its normal form.
// SPEC: https://url.spec.whatwg.org/#concept-host-parser. A domain that is not ASCII fails here.
std::optional<std::string> ParseHost(std::string_view text, bool isSpecial) {
  if (text.starts_with('[')) {
    const std::optional<Ipv6Pieces> pieces =
        text.ends_with(']') ? ParseIpv6(text.substr(1, text.size() - 2)) : std::nullopt;
    return pieces ? std::make_optional(WriteIpv6(*pieces)) : std::nullopt;
  }
  if (!isSpecial) {
    return text.find_first_of(kForbiddenHostCharacters) == std::string_view::npos
               ? std::make_optional(Encode(text, ""))
               : std::nullopt;
  }
  const std::vector<std::uint8_t> bytes = UrlDecode(text);
  std::string domain(bytes.begin(), bytes.end());
  if (domain.empty() || std::ranges::any_of(domain, &IsForbiddenInDomain)) {
    return std::nullopt;
  }
  domain = StringUtils::ToLowerAscii(domain);
  return EndsInNumber(domain) ? ParseIpv4(domain) : std::make_optional(std::move(domain));
}

/// Find the colon before the port. Those in the brackets of an IPv6 address do not count.
std::size_t FindPortColon(std::string_view text) {
  bool inBrackets = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == ':' && !inBrackets) {
      return i;
    }
    if (text[i] == '[' || text[i] == ']') {
      inBrackets = text[i] == '[';
    }
  }
  return std::string_view::npos;
}

std::string_view LeadingDigits(std::string_view text) {
  const auto end = std::ranges::find_if_not(text, &StringUtils::IsAsciiDigit);
  return text.substr(0, static_cast<std::size_t>(end - text.begin()));
}

}  // namespace

std::optional<Url> Url::Parse(std::string_view input, const Url* base) {
  if (input.size() > kMaximumSize) {
    return std::nullopt;
  }
  const std::string text = RemoveTabsAndNewlines(TrimControlsAndSpaces(input));
  std::string_view rest = text;
  const std::optional<std::string_view> fragment = SplitUrlAt(rest, '#');
  const std::optional<std::string_view> query = SplitUrlAt(rest, '?');
  const std::optional<std::string_view> scheme = SplitUrlScheme(rest);
  if (!scheme && base == nullptr) {
    return std::nullopt;
  }

  Url url;
  url.scheme_ = scheme ? StringUtils::ToLowerAscii(*scheme) : base->scheme_;
  if (query) {
    url.setQuery(*query);
  }
  if (fragment) {
    url.fragment_ = Encode(*fragment, kFragmentEncodeSet);
  }
  const bool isValid =
      scheme ? url.parseWithScheme(rest, base) : url.parseWithoutScheme(rest, *base);
  return isValid && url.size() <= kMaximumSize ? std::make_optional(std::move(url)) : std::nullopt;
}

std::string Url::href() const {
  std::string result = protocol();
  if (host_) {
    result += "//";
    if (hasCredentials()) {
      result += username_;
      if (!password_.empty()) {
        result += ':';
        result += password_;
      }
      result += '@';
    }
    result += host();
  } else if (!hasOpaquePath_ && path_.starts_with("//")) {
    // SPEC: https://url.spec.whatwg.org/#concept-url-serializer: without this, the path would be
    // read as a host.
    result += "/.";
  }
  result += path_;
  if (query_) {
    result += '?';
    result += *query_;
  }
  if (fragment_) {
    result += '#';
    result += *fragment_;
  }
  return result;
}

std::string Url::origin() const {
  if (scheme_ == "blob") {
    // SPEC: https://url.spec.whatwg.org/#concept-url-origin: only these schemes count in the path.
    const std::optional<Url> source = Parse(path_);
    return source && (source->scheme_ == "http" || source->scheme_ == "https") ? source->origin()
                                                                               : "null";
  }
  return isSpecial() && !isFile() ? protocol() + "//" + host() : "null";
}

std::string Url::host() const {
  std::string result(hostname());
  if (port_) {
    result += ':';
    result += port();
  }
  return result;
}

std::string_view Url::hostname() const {
  return host_ ? std::string_view(*host_) : std::string_view();
}

std::string Url::port() const {
  return port_ ? std::to_string(*port_) : std::string();
}

std::string Url::search() const {
  return query_ && !query_->empty() ? '?' + *query_ : std::string();
}

std::string Url::hash() const {
  return fragment_ && !fragment_->empty() ? '#' + *fragment_ : std::string();
}

bool Url::isSpecial() const {
  return FindSpecialScheme(scheme_) != nullptr;
}

std::size_t Url::size() const {
  constexpr std::size_t kDelimitersAndPort = 16;
  return scheme_.size() + username_.size() + password_.size() + hostname().size() + path_.size() +
         (query_ ? query_->size() : 0) + (fragment_ ? fragment_->size() : 0) + kDelimitersAndPort;
}

bool Url::startsWithPathDelimiter(std::string_view text) const {
  return !text.empty() && pathDelimiters().find(text.front()) != std::string_view::npos;
}

std::string_view Url::takeSegment(std::string_view& rest) const {
  const std::size_t end = std::min(rest.find_first_of(pathDelimiters()), rest.size());
  const std::string_view segment = rest.substr(0, end);
  rest.remove_prefix(end);
  return segment;
}

bool Url::parseWithScheme(std::string_view rest, const Url* base) {
  const bool hasSameScheme = base != nullptr && base->scheme_ == scheme_;
  if (isFile()) {
    return parseFile(rest, hasSameScheme ? base : nullptr);
  }
  if (isSpecial()) {
    // SPEC: https://url.spec.whatwg.org/#special-relative-or-authority-state: `http:a` is relative
    // to an `http` URL.
    return hasSameScheme && !rest.starts_with("//") ? parseWithoutScheme(rest, *base)
                                                    : parseAuthority(rest);
  }
  if (rest.starts_with("//")) {
    return parseAuthority(rest);
  }
  if (rest.starts_with('/')) {
    appendPath(rest.substr(1));
    return true;
  }
  hasOpaquePath_ = true;
  path_ = Encode(rest, "");
  if (path_.ends_with(' ')) {
    // SPEC: https://url.spec.whatwg.org/#cannot-be-a-base-url-path-state: a space before the query
    // or the fragment is encoded, so that it stays if these are removed.
    path_.pop_back();
    path_ += "%20";
  }
  return true;
}

bool Url::parseWithoutScheme(std::string_view rest, const Url& base) {
  if (base.hasOpaquePath_) {
    if (!rest.empty() || query_ || !fragment_) {
      return false;
    }
    path_ = base.path_;
    hasOpaquePath_ = true;
    query_ = base.query_;
    return true;
  }
  if (isFile()) {
    return parseFile(rest, &base);
  }
  if (startsWithPathDelimiter(rest) && startsWithPathDelimiter(rest.substr(1))) {
    return parseAuthority(rest);
  }
  username_ = base.username_;
  password_ = base.password_;
  host_ = base.host_;
  port_ = base.port_;
  if (startsWithPathDelimiter(rest)) {
    appendPath(rest.substr(1));
    return true;
  }
  path_ = base.path_;
  if (!rest.empty()) {
    removeLastSegment();
    appendPath(rest);
  } else if (!query_) {
    query_ = base.query_;
  }
  return true;
}

// SPEC: https://url.spec.whatwg.org/#file-state and #file-slash-state
bool Url::parseFile(std::string_view rest, const Url* base) {
  host_ = base != nullptr ? base->host_ : std::make_optional<std::string>();
  if (startsWithPathDelimiter(rest)) {
    rest.remove_prefix(1);
    if (startsWithPathDelimiter(rest)) {
      return parseFileHost(rest.substr(1));
    }
    if (base != nullptr && !StartsWithDriveLetter(rest) && PathStartsWithDriveLetter(base->path_)) {
      path_ = base->path_.substr(0, 3);
    }
  } else if (base != nullptr) {
    if (rest.empty()) {
      path_ = base->path_;
      if (!query_) {
        query_ = base->query_;
      }
      return true;
    }
    if (!StartsWithDriveLetter(rest)) {
      path_ = base->path_;
      removeLastSegment();
    }
  }
  appendPath(rest);
  return true;
}

// SPEC: https://url.spec.whatwg.org/#file-host-state
bool Url::parseFileHost(std::string_view rest) {
  const std::string_view path = rest;
  const std::string_view host = takeSegment(rest);
  if (IsDriveLetter(host)) {
    host_ = std::string();
    appendPath(path);
    return true;
  }
  if (!setFileHost(host)) {
    return false;
  }
  setPathAfterAuthority(rest);
  return true;
}

/// Parse the rest of the URL from the `//` before the host on.
bool Url::parseAuthority(std::string_view rest) {
  // SPEC: https://url.spec.whatwg.org/#special-authority-ignore-slashes-state
  rest.remove_prefix(isSpecial() ? std::min(rest.find_first_not_of(pathDelimiters()), rest.size())
                                 : 2);
  std::string_view authority = takeSegment(rest);
  if (const std::size_t at = authority.rfind('@'); at != std::string_view::npos) {
    std::string_view username = authority.substr(0, at);
    const std::optional<std::string_view> password = SplitUrlAt(username, ':');
    username_ = Encode(username, kUserInfoEncodeSet);
    password_ = Encode(password.value_or(""), kUserInfoEncodeSet);
    authority.remove_prefix(at + 1);
    if (authority.empty()) {
      return false;
    }
  }
  if (!setHostAndPort(authority, HostSource::Parser)) {
    return false;
  }
  setPathAfterAuthority(rest);
  return true;
}

void Url::setPathAfterAuthority(std::string_view text) {
  if (startsWithPathDelimiter(text)) {
    appendPath(text.substr(1));
  } else if (!text.empty() || isSpecial()) {
    appendPath(text);
  }
}

void Url::appendPath(std::string_view text) {
  while (true) {
    const std::string_view segment = takeSegment(text);
    const int dots = CountDots(segment);
    if (dots == 2) {
      removeLastSegment();
    }
    if (dots == 0) {
      appendSegment(segment);
    } else if (text.empty()) {
      path_ += '/';
    }
    if (text.empty()) {
      return;
    }
    text.remove_prefix(1);
  }
}

void Url::appendSegment(std::string_view segment) {
  const bool isDriveLetter = isFile() && path_.empty() && IsDriveLetter(segment);
  path_ += '/';
  AppendPercentEncoded(path_, segment, kUrlPathEncodeSet);
  if (isDriveLetter) {
    path_ = {'/', segment.front(), ':'};
  }
}

// SPEC: https://url.spec.whatwg.org/#shorten-a-urls-path
void Url::removeLastSegment() {
  if (isFile() && path_.size() == 3 && PathStartsWithDriveLetter(path_)) {
    return;
  }
  const std::size_t start = path_.rfind('/');
  path_.resize(start != std::string::npos ? start : 0);
}

bool Url::canHaveEmptyHost(HostSource source) const {
  return !isSpecial() && (source == HostSource::Parser || (!hasCredentials() && !port_));
}

// SPEC: https://url.spec.whatwg.org/#host-state and #port-state
bool Url::setHostAndPort(std::string_view text, HostSource source) {
  const std::size_t colon = FindPortColon(text);
  const bool hasPort = colon != std::string_view::npos;
  const std::string_view hostText = text.substr(0, colon);
  if (hasPort && source == HostSource::HostnameSetter) {
    return false;
  }
  if (hostText.empty() && (hasPort || !canHaveEmptyHost(source))) {
    return false;
  }
  std::optional<std::string> host = ParseHost(hostText, isSpecial());
  if (!host) {
    return false;
  }
  host_ = std::move(host);
  if (!hasPort) {
    return true;
  }
  const std::string_view portText = text.substr(colon + 1);
  const std::string_view digits = LeadingDigits(portText);
  if (source == HostSource::Parser && digits.size() != portText.size()) {
    return false;
  }
  return digits.empty() || setPortFromDigits(digits);
}

bool Url::setFileHost(std::string_view text) {
  if (text.empty()) {
    host_ = std::string();
    return true;
  }
  std::optional<std::string> host = ParseHost(text, /*isSpecial=*/true);
  if (!host) {
    return false;
  }
  host_ = *host == "localhost" ? std::string() : *std::move(host);
  return true;
}

bool Url::setPortFromDigits(std::string_view digits) {
  std::uint16_t port = 0;
  if (std::from_chars(digits.data(), digits.data() + digits.size(), port).ec != std::errc()) {
    return false;
  }
  const SpecialScheme* special = FindSpecialScheme(scheme_);
  port_ = special != nullptr && special->defaultPort == port ? std::nullopt : std::optional(port);
  return true;
}

void Url::setQuery(std::string_view text) {
  query_ = Encode(text, isSpecial() ? kSpecialQueryEncodeSet : kUrlQueryEncodeSet);
}

void Url::changeWithinLimit(std::string_view value, const auto& change) {
  if (value.size() > kMaximumSize) {
    return;
  }
  Url previous = *this;
  change(*this);
  if (size() > kMaximumSize) {
    *this = std::move(previous);
  }
}

// SPEC: https://url.spec.whatwg.org/#scheme-state with a state override.
bool Url::canChangeSchemeTo(std::string_view scheme) const {
  return (FindSpecialScheme(scheme) != nullptr) == isSpecial() &&
         !(scheme == "file" && (hasCredentials() || port_)) && !(isFile() && hostname().empty());
}

bool Url::setProtocol(std::string_view value) {
  if (value.size() > kMaximumSize) {
    return true;
  }
  const std::string text = RemoveTabsAndNewlines(value) + ':';
  std::string_view rest = text;
  const std::optional<std::string_view> authored = SplitUrlScheme(rest);
  if (!authored) {
    return true;
  }
  const std::string scheme = StringUtils::ToLowerAscii(*authored);
  if (!canChangeSchemeTo(scheme)) {
    return true;
  }
  changeWithinLimit(value, [&scheme](Url& url) {
    url.scheme_ = scheme;
    const SpecialScheme* special = FindSpecialScheme(scheme);
    if (url.port_ && special != nullptr && special->defaultPort == url.port_) {
      url.port_ = std::nullopt;
    }
  });
  return true;
}

bool Url::setUsername(std::string_view value) {
  if (!canHaveCredentialsOrPort()) {
    return false;
  }
  changeWithinLimit(value,
                    [value](Url& url) { url.username_ = Encode(value, kUserInfoEncodeSet); });
  return true;
}

bool Url::setPassword(std::string_view value) {
  if (!canHaveCredentialsOrPort()) {
    return false;
  }
  changeWithinLimit(value,
                    [value](Url& url) { url.password_ = Encode(value, kUserInfoEncodeSet); });
  return true;
}

bool Url::setHost(std::string_view value) {
  return setHostFrom(value, HostSource::HostSetter);
}

bool Url::setHostname(std::string_view value) {
  return setHostFrom(value, HostSource::HostnameSetter);
}

bool Url::setHostFrom(std::string_view value, HostSource source) {
  if (hasOpaquePath_) {
    return false;
  }
  changeWithinLimit(value, [value, source](Url& url) {
    const std::string text = RemoveTabsAndNewlines(value);
    std::string_view host = text;
    host = host.substr(0, host.find_first_of("?#"));
    host = url.takeSegment(host);
    // SPEC: https://url.spec.whatwg.org/#host-state: the host stays if only the port is not valid.
    (void)(url.isFile() ? url.setFileHost(host) : url.setHostAndPort(host, source));
  });
  return true;
}

bool Url::setPort(std::string_view value) {
  if (!canHaveCredentialsOrPort()) {
    return false;
  }
  if (value.empty()) {
    port_ = std::nullopt;
    return true;
  }
  if (value.size() > kMaximumSize) {
    return true;
  }
  const std::string text = RemoveTabsAndNewlines(value);
  if (const std::string_view digits = LeadingDigits(text); !digits.empty()) {
    (void)setPortFromDigits(digits);
  }
  return true;
}

bool Url::setPathname(std::string_view value) {
  if (hasOpaquePath_) {
    return false;
  }
  changeWithinLimit(value, [value](Url& url) {
    // INVARIANT: The value can be a part of the old path, so it is copied before the path changes.
    const std::string text = RemoveTabsAndNewlines(value);
    url.path_.clear();
    url.setPathAfterAuthority(text);
    if (url.path_.empty() && !url.host_) {
      // SPEC: https://url.spec.whatwg.org/#path-start-state: only a URL with a host can have an
      // empty path.
      url.path_ = '/';
    }
  });
  return true;
}

bool Url::setSearch(std::string_view value) {
  changeWithinLimit(value, [value](Url& url) {
    if (value.empty()) {
      url.query_ = std::nullopt;
    } else {
      url.setQuery(RemoveTabsAndNewlines(value.substr(value.starts_with('?') ? 1 : 0)));
    }
  });
  return true;
}

bool Url::setHash(std::string_view value) {
  changeWithinLimit(value, [value](Url& url) {
    if (value.empty()) {
      url.fragment_ = std::nullopt;
    } else {
      url.fragment_ = Encode(RemoveTabsAndNewlines(value.substr(value.starts_with('#') ? 1 : 0)),
                             kFragmentEncodeSet);
    }
  });
  return true;
}

}  // namespace donner::parser
