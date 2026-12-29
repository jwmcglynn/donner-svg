#include "donner/svg/resources/UrlReference.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <span>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/Utils.h"
#include "donner/base/encoding/UrlDecode.h"

namespace donner::svg {

namespace {

/// Components of a URL reference, split per RFC 3986 appendix B.
struct UrlComponents {
  std::optional<std::string_view> scheme;
  std::optional<std::string_view> authority;
  std::string_view path;
  std::optional<std::string_view> query;
  std::optional<std::string_view> fragment;
};

bool IsSchemeChar(char ch, bool first) {
  const auto uch = static_cast<unsigned char>(ch);
  if (std::isalpha(uch) != 0) {
    return true;
  }
  return !first && (std::isdigit(uch) != 0 || ch == '+' || ch == '-' || ch == '.');
}

std::optional<std::string_view> SplitScheme(std::string_view& rest) {
  const std::size_t colon = rest.find(':');
  if (colon == std::string_view::npos || colon == 0) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < colon; ++i) {
    if (!IsSchemeChar(rest[i], i == 0)) {
      return std::nullopt;
    }
  }
  const std::string_view scheme = rest.substr(0, colon);
  rest.remove_prefix(colon + 1);
  return scheme;
}

/// Remove the text from the first \p delimiter on from \p rest, and return what follows it.
std::optional<std::string_view> SplitAfter(std::string_view& rest, char delimiter) {
  const std::size_t position = rest.find(delimiter);
  if (position == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view component = rest.substr(position + 1);
  rest = rest.substr(0, position);
  return component;
}

UrlComponents SplitUrl(std::string_view url) {
  UrlComponents result;
  std::string_view rest = url;
  result.fragment = SplitAfter(rest, '#');
  result.query = SplitAfter(rest, '?');
  result.scheme = SplitScheme(rest);
  if (rest.starts_with("//")) {
    const std::size_t end = std::min(rest.find('/', 2), rest.size());
    result.authority = rest.substr(2, end - 2);
    rest.remove_prefix(end);
  }
  result.path = rest;
  return result;
}

/**
 * Apply one path segment to the output stack of \ref RemoveDotSegments.
 *
 * @return True if the output must end with a `/` should this be the final segment.
 */
bool ApplyPathSegment(std::vector<std::string_view>& segments, std::string_view segment, bool last,
                      bool absolute) {
  if (segment == ".") {
    return true;
  }
  if (segment == "..") {
    if (!segments.empty() && segments.back() != "..") {
      segments.pop_back();
    } else if (!absolute) {
      segments.push_back(segment);
    }
    return true;
  }
  if (!last || !segment.empty()) {
    segments.push_back(segment);
    return false;
  }
  return !segments.empty();
}

std::string JoinPathSegments(std::span<const std::string_view> segments, bool absolute,
                             bool trailingDirectory) {
  // A relative path whose first remaining segment is empty must not become root-absolute.
  std::string result = absolute ? "/" : (!segments.empty() && segments.front().empty() ? "./" : "");
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i != 0) {
      result += '/';
    }
    result += segments[i];
  }
  if (trailingDirectory && !segments.empty()) {
    result += '/';
  }
  return result;
}

/**
 * Remove `.` and `..` segments (RFC 3986 section 5.2.4). For an absolute path, `..` cannot rise
 * above the root. For a relative path, unmatched `..` segments are kept so the path stays relative
 * to the same (unknown) base.
 */
std::string RemoveDotSegments(std::string_view path) {
  const bool absolute = path.starts_with('/');
  std::vector<std::string_view> segments;
  bool trailingDirectory = false;
  std::string_view rest = absolute ? path.substr(1) : path;
  while (true) {
    const std::size_t slash = rest.find('/');
    const bool last = slash == std::string_view::npos;
    trailingDirectory = ApplyPathSegment(segments, rest.substr(0, slash), last, absolute);
    if (last) {
      break;
    }
    rest.remove_prefix(slash + 1);
  }
  return JoinPathSegments(segments, absolute, trailingDirectory);
}

/// Merge a relative-path reference with the base path (RFC 3986 section 5.2.3).
std::string MergePaths(const UrlComponents& base, std::string_view referencePath) {
  if (base.authority.has_value() && base.path.empty()) {
    return "/" + std::string(referencePath);
  }
  const std::size_t lastSlash = base.path.rfind('/');
  if (lastSlash == std::string_view::npos) {
    return std::string(referencePath);
  }
  return std::string(base.path.substr(0, lastSlash + 1)) + std::string(referencePath);
}

/**
 * Keep a normalized path from changing how the recomposed URL parses (RFC 3986 section 4.2 and
 * 5.2.4): without an authority, a path starting with `//` would read as an authority, and without
 * a scheme, a first segment containing `:` would read as a scheme and a leading space would be
 * stripped.
 */
std::string DisambiguatePath(std::string path, bool hasScheme, bool hasAuthority) {
  if (!hasAuthority && path.starts_with("//")) {
    return "/." + path;
  }
  if (!hasScheme && !hasAuthority && !path.starts_with('/')) {
    const std::size_t firstSegmentEnd = path.find('/');
    if (path.substr(0, firstSegmentEnd).find(':') != std::string::npos ||
        (!path.empty() && IsStrippedAtUrlEnds(path.front()))) {
      return "./" + path;
    }
  }
  return path;
}

std::string Recompose(std::optional<std::string_view> scheme,
                      std::optional<std::string_view> authority, std::string_view normalizedPath,
                      std::optional<std::string_view> query,
                      std::optional<std::string_view> fragment) {
  const std::string path =
      DisambiguatePath(std::string(normalizedPath), scheme.has_value(), authority.has_value());
  std::string result;
  if (scheme.has_value()) {
    result.append(*scheme).append(":");
  }
  if (authority.has_value()) {
    result.append("//").append(*authority);
  }
  result.append(path);
  if (query.has_value()) {
    result.append("?").append(*query);
  }
  if (fragment.has_value()) {
    result.append("#").append(*fragment);
  }
  return result;
}

bool IsOpaque(const UrlComponents& url) {
  return url.scheme.has_value() && !url.authority.has_value() && !url.path.starts_with('/');
}

/// Drop the fragment of \p base. If that leaves a space at the end, percent-encode it, so that it
/// stays a part of the URL. Uses \p storage for a result that is not a part of \p base.
std::string_view WithoutFragment(std::string_view base UTILS_LIFETIME_BOUND,
                                 std::string& storage UTILS_LIFETIME_BOUND) {
  const std::string_view url = base.substr(0, base.find('#'));
  if (url.empty() || !IsStrippedAtUrlEnds(url.back())) {
    return url;
  }
  storage = url.substr(0, url.size() - 1);
  storage += EncodeUrlFragment(url.substr(url.size() - 1));
  return storage;
}

// SPEC: https://url.spec.whatwg.org/#query-percent-encode-set and #path-percent-encode-set,
// without the control and non-ASCII characters, which both sets contain.
constexpr std::string_view kEncodedInQuery = " \"#<>";
constexpr std::string_view kEncodedInPath = " \"#<>?^`{}";

/// Whether \p c is in \p encoded, a control character, or not ASCII.
bool IsPercentEncoded(char c, std::string_view encoded) {
  const auto byte = static_cast<unsigned char>(c);
  return byte < 0x20 || byte > 0x7E || encoded.find(c) != std::string_view::npos;
}

std::array<char, 3> PercentEncode(char c) {
  constexpr std::string_view kHexDigits = "0123456789ABCDEF";
  const auto byte = static_cast<unsigned char>(c);
  return {'%', kHexDigits[byte >> 4], kHexDigits[byte & 0xF]};
}

/// Append \p text to \p result, with each byte percent-encoded for which \ref IsPercentEncoded is
/// true.
void AppendPercentEncoded(std::string& result, std::string_view text, std::string_view encoded) {
  for (const char c : text) {
    if (IsPercentEncoded(c, encoded)) {
      const std::array<char, 3> escape = PercentEncode(c);
      result.append(escape.data(), escape.size());
    } else {
      result += c;
    }
  }
}

/// Change the scheme and the host of \p url to lowercase. URLs that differ only there are equal.
// SPEC: https://www.rfc-editor.org/rfc/rfc3986#section-6.2.2.1. The rest of the URL has case.
void LowercaseSchemeAndHost(std::string& url) {
  const auto lowercase = [&url](std::string_view part) {
    const auto begin = url.begin() + (part.data() - url.data());
    std::transform(begin, begin + static_cast<std::ptrdiff_t>(part.size()), begin,
                   [](char c) { return StringUtils::ToLowerAscii(c); });
  };
  const UrlComponents components = SplitUrl(url);
  if (components.scheme.has_value()) {
    lowercase(*components.scheme);
  }
  if (components.authority.has_value()) {
    const std::size_t userEnd = components.authority->rfind('@');
    lowercase(userEnd == std::string_view::npos ? *components.authority
                                                : components.authority->substr(userEnd + 1));
  }
}

/// Percent-encode the characters of the file path \p path that have a meaning in a URL.
std::string EncodeFilePath(std::string_view path) {
  std::string result;
  AppendPercentEncoded(result, path, std::string(kEncodedInPath) + "%\\");
  return result;
}

std::uint64_t& BaseUrlBytesRead() {
  thread_local std::uint64_t bytes = 0;
  return bytes;
}

/**
 * Compare \p url at \p offset with \p text, as \ref AppendPercentEncoded would write it.
 *
 * @param url Part of a document URL, which has no character that is in \p encoded.
 * @param offset Start of the comparison. Set to its end.
 * @param text Text that is not percent-encoded yet.
 * @param encoded Characters to percent-encode.
 * @param lowercase Whether to change the encoded text to lowercase, as in the host of \p url.
 * @return True if all of \p text is at \p offset.
 */
bool SkipEncoded(std::string_view url, std::size_t& offset, std::string_view text,
                 std::string_view encoded, bool lowercase = false) {
  const auto skip = [&](char c) {
    if (offset == url.size() || url[offset] != (lowercase ? StringUtils::ToLowerAscii(c) : c)) {
      return false;
    }
    ++offset;
    return true;
  };
  const std::size_t start = offset;
  // INVARIANT: A character that \p url contains as it is needs no encoding, so it is tried first.
  const bool matches = std::ranges::all_of(text, [&](char c) {
    return skip(c) || (IsPercentEncoded(c, encoded) && std::ranges::all_of(PercentEncode(c), skip));
  });
  BaseUrlBytesRead() += offset - start;
  return matches;
}

/// Whether \p url is \p text after percent-encoding, see \ref SkipEncoded.
bool EqualsEncoded(std::string_view url, std::string_view text, std::string_view encoded) {
  std::size_t offset = 0;
  return SkipEncoded(url, offset, text, encoded) && offset == url.size();
}

}  // namespace

std::uint64_t BaseUrlBytesReadForTesting() {
  return BaseUrlBytesRead();
}

std::optional<std::string> ResolveUrlReference(std::optional<std::string_view> base,
                                               std::string_view reference) {
  std::string storage;
  const std::string_view url = StripUrlWhitespace(reference, storage);
  const UrlComponents ref = SplitUrl(url);
  if (IsOpaque(ref)) {
    // INVARIANT: An opaque URL such as `data:` has no path hierarchy, so keep it as it is.
    return storage.empty() ? std::string(url) : std::move(storage);
  }
  if (ref.scheme.has_value()) {
    return Recompose(ref.scheme, ref.authority, RemoveDotSegments(ref.path), ref.query,
                     ref.fragment);
  }

  if (!base.has_value()) {
    return std::nullopt;
  }
  BaseUrlBytesRead() += base->size();
  std::string baseStorage;
  const std::string_view strippedBase = StripUrlWhitespace(*base, baseStorage);
  if (IsOpaque(SplitUrl(strippedBase))) {
    return std::nullopt;
  }
  std::string encodedBase;
  const UrlComponents baseUrl = SplitUrl(WithoutFragment(strippedBase, encodedBase));
  if (ref.authority.has_value()) {
    return Recompose(baseUrl.scheme, ref.authority, RemoveDotSegments(ref.path), ref.query,
                     ref.fragment);
  }

  std::string path;
  std::optional<std::string_view> query = ref.query;
  if (ref.path.empty()) {
    path = RemoveDotSegments(baseUrl.path);
    if (!query.has_value()) {
      query = baseUrl.query;
    }
  } else if (ref.path.starts_with('/')) {
    path = RemoveDotSegments(ref.path);
  } else {
    path = RemoveDotSegments(MergePaths(baseUrl, ref.path));
  }
  return Recompose(baseUrl.scheme, baseUrl.authority, path, query, ref.fragment);
}

bool IsHierarchicalUrl(std::string_view url) {
  BaseUrlBytesRead() += url.size();
  std::string storage;
  return !IsOpaque(SplitUrl(StripUrlWhitespace(url, storage)));
}

std::string ResolveDocumentUrl(std::string_view base, std::string_view reference) {
  std::string storage;
  std::string_view url = StripUrlWhitespace(reference, storage);
  url = url.substr(0, url.find('#'));
  const std::size_t queryStart = std::min(url.find('?'), url.size());
  std::string encoded;
  encoded.reserve(url.size());
  AppendPercentEncoded(encoded, url.substr(0, queryStart), kEncodedInPath);
  if (queryStart < url.size()) {
    encoded += '?';
    AppendPercentEncoded(encoded, url.substr(queryStart + 1), kEncodedInQuery);
  }
  LowercaseSchemeAndHost(encoded);
  return ResolveUrlReference(base, encoded).value_or("");
}

DocumentUrlMatcher::DocumentUrlMatcher(std::string_view documentUrl)
    : comparable_(!documentUrl.empty() && documentUrl.size() <= kMaximumDocumentUrlBytes) {
  if (!comparable_) {
    return;
  }
  const UrlComponents document = SplitUrl(documentUrl);
  scheme_ = document.scheme;
  authority_ = document.authority;
  path_ = document.path;
  query_ = document.query;
  opaque_ = IsOpaque(document);
  absolute_ = path_.starts_with('/');
  // INVARIANT: This removes what DisambiguatePath() and JoinPathSegments() put in front of a path.
  if (!authority_.has_value() &&
      (path_.starts_with("/.//") || (!scheme_.has_value() && path_.starts_with("./")))) {
    path_.remove_prefix(2);
  }

  sameScheme_ = sameAuthority_ = samePath_ = sameQuery_ = true;
  // INVARIANT: No relative path names a document URL that has an authority and an empty path, since
  // MergePaths() puts a `/` in front of it.
  if (!authority_.has_value() || !path_.empty()) {
    folder_ = Folder{path_.rfind('/') + 1, 0};
  }
}

DocumentUrlMatcher::DocumentUrlMatcher(std::string_view documentUrl,
                                       std::optional<std::string_view> resourceUrl)
    : DocumentUrlMatcher(documentUrl) {
  sameScheme_ = sameAuthority_ = samePath_ = sameQuery_ = false;
  folder_.reset();
  if (!comparable_ || !resourceUrl.has_value()) {
    return;
  }
  const std::string resolved = ResolveDocumentUrl(documentUrl, *resourceUrl);
  const UrlComponents resource = SplitUrl(resolved);
  if (IsOpaque(resource)) {
    return;
  }
  sameScheme_ = resource.scheme == scheme_;
  sameAuthority_ = resource.authority == authority_;
  samePath_ = resource.path == SplitUrl(documentUrl).path;
  sameQuery_ = resource.query == query_;

  const bool absolute =
      resource.path.starts_with('/') || (resource.authority.has_value() && resource.path.empty());
  if (absolute == absolute_) {
    std::string_view folderPath = resource.path.substr(0, resource.path.rfind('/') + 1);
    if (folderPath.starts_with('/')) {
      folderPath.remove_prefix(1);
    }
    folder_ = follow(rootFolder(), folderPath);
  }
}

bool DocumentUrlMatcher::matches(std::string_view reference) const {
  if (!comparable_ || reference.size() > kMaximumDocumentReferenceBytes) {
    return false;
  }
  std::string storage;
  const UrlComponents ref = SplitUrl(StripUrlWhitespace(reference, storage));
  if (IsOpaque(ref) != opaque_ || !matchesOrigin(ref.scheme, ref.authority)) {
    return false;
  }
  const bool relative = !ref.scheme.has_value() && !ref.authority.has_value();
  if (relative && ref.path.empty()) {
    return matchesWithoutPath(ref.query);
  }
  return matchesQuery(ref.query) && matchesPath(ref.path);
}

/// Whether a reference with \p scheme and \p authority, each `std::nullopt` if the reference does
/// not have it, leads to the scheme and the authority of the document.
bool DocumentUrlMatcher::matchesOrigin(std::optional<std::string_view> scheme,
                                       std::optional<std::string_view> authority) const {
  if (!scheme.has_value()) {
    return sameScheme_ && (authority.has_value() ? matchesAuthority(authority) : sameAuthority_);
  }
  return matchesScheme(*scheme) && matchesAuthority(authority);
}

/// Whether a reference that has nothing before \p query names the document. It has the path of the
/// resource, and without a query of its own also the query of the resource.
bool DocumentUrlMatcher::matchesWithoutPath(std::optional<std::string_view> query) const {
  return samePath_ && (query.has_value() ? matchesQuery(query) : sameQuery_);
}

/// Whether \p path leads to the path of the document. It is empty only after a scheme or an
/// authority, and has no hierarchy if the URL of the document has none.
bool DocumentUrlMatcher::matchesPath(std::string_view path) const {
  if (path.empty()) {
    return path_.empty();
  }
  if (opaque_) {
    return EqualsEncoded(path_, path, kEncodedInPath);
  }
  std::optional<Folder> end;
  if (!path.starts_with('/')) {
    end = folder_.has_value() ? follow(*folder_, path) : std::nullopt;
  } else if (absolute_) {
    end = follow(rootFolder(), path.substr(1));
  }
  return end.has_value() && end->otherSegments == 0 && end->offset == path_.size();
}

/// Apply a `..` segment to \p folder.
///
/// @return False if the path cannot lead to the document any more.
bool DocumentUrlMatcher::leaveFolder(Folder& folder) const {
  if (folder.otherSegments > 0) {
    --folder.otherSegments;
    return true;
  }
  const bool atRoot = folder.offset == rootFolder().offset;
  if (atRoot && absolute_) {
    return true;
  }
  if (!atRoot) {
    const std::size_t parent = path_.substr(0, folder.offset - 1).rfind('/') + 1;
    const std::size_t size = folder.offset - parent;
    BaseUrlBytesRead() += size;
    if (path_.substr(parent, size) != "../") {
      folder.offset = parent;
      return true;
    }
  }
  // INVARIANT: RemoveDotSegments() keeps each `..` of a relative path that has no folder before it,
  // so the document URL must have it too.
  if (!path_.substr(folder.offset).starts_with("../")) {
    return false;
  }
  folder.offset += 3;
  return true;
}

/// Apply a segment that is not a dot segment to \p folder. The \p last segment is a file name.
void DocumentUrlMatcher::enterSegment(Folder& folder, std::string_view segment, bool last) const {
  std::size_t end = folder.offset;
  if (folder.otherSegments > 0 || !SkipEncoded(path_, end, segment, kEncodedInPath) ||
      !(last ? end == path_.size() : path_.substr(end).starts_with('/'))) {
    ++folder.otherSegments;
    return;
  }
  folder.offset = last ? end : end + 1;
}

/// Follow \p path from \p folder, with the same rules for each segment as ApplyPathSegment().
///
/// @return `std::nullopt` if the path does not lead to the document, whatever follows it.
std::optional<DocumentUrlMatcher::Folder> DocumentUrlMatcher::follow(Folder folder,
                                                                     std::string_view path) const {
  std::size_t start = 0;
  while (true) {
    // INVARIANT: A reference can have hundreds of segments of one or two characters. This loop
    // costs less for them than a call of find() for each one.
    std::size_t end = start;
    while (end < path.size() && path[end] != '/') {
      ++end;
    }
    const std::string_view segment = path.substr(start, end - start);
    const bool last = end == path.size();
    if (segment == "..") {
      if (!leaveFolder(folder)) {
        return std::nullopt;
      }
    } else if (segment != "." && !(last && segment.empty())) {
      enterSegment(folder, segment, last);
    }
    if (last) {
      return folder;
    }
    start = end + 1;
  }
}

bool DocumentUrlMatcher::matchesScheme(std::string_view scheme) const {
  return scheme_.has_value() && StringUtils::Equals<StringComparison::IgnoreCase>(scheme, *scheme_);
}

bool DocumentUrlMatcher::matchesAuthority(std::optional<std::string_view> authority) const {
  if (!authority.has_value() || !authority_.has_value()) {
    return authority.has_value() == authority_.has_value();
  }
  const std::size_t hostStart = authority->rfind('@') + 1;
  std::size_t offset = 0;
  return SkipEncoded(*authority_, offset, authority->substr(0, hostStart), kEncodedInPath) &&
         SkipEncoded(*authority_, offset, authority->substr(hostStart), kEncodedInPath,
                     /*lowercase=*/true) &&
         offset == authority_->size();
}

bool DocumentUrlMatcher::matchesQuery(std::optional<std::string_view> query) const {
  if (!query.has_value() || !query_.has_value()) {
    return query.has_value() == query_.has_value();
  }
  return EqualsEncoded(*query_, *query, kEncodedInQuery);
}

bool IsSameDocumentUrl(std::string_view documentUrl, std::string_view reference) {
  return DocumentUrlMatcher(documentUrl).matches(reference);
}

std::string UrlFromFileName(std::string_view name) {
  return ResolveDocumentUrl("", "./" + EncodeFilePath(name));
}

std::string FileUrlFromPath(const std::filesystem::path& absolutePath) {
  const std::string path = absolutePath.generic_string();
  return (path.starts_with('/') ? "file://" : "file:///") + EncodeFilePath(path);
}

}  // namespace donner::svg
