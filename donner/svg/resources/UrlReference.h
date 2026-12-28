#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/Utils.h"

namespace donner::svg {

/**
 * Resolve a URL reference against a base URL, following RFC 3986 section 5.2.
 *
 * This is used to resolve URLs that appear inside an externally loaded resource, such as an
 * `@import` inside an imported stylesheet, which resolve against that resource's own URL rather
 * than the document's.
 *
 * Unlike RFC 3986, the base may itself be a relative reference (for example
 * `../styles/main.css`), because Donner passes document-relative URLs to the caller's
 * \ref ResourceLoaderInterface, which resolves them against the document location. In that case
 * the result is also relative to the document, and leading `..` segments that cannot be removed
 * against the relative base are preserved instead of being dropped. An empty base represents the
 * document itself. Dot segments are removed from the result, so equivalent references produce the
 * same string.
 *
 * Resolution is a pure string transformation: it grants no access by itself. Every resolved URL is
 * still fetched through the caller's loader, which enforces its own policy (for example the
 * sandbox root of \ref SandboxedFileResourceLoader).
 *
 * Surrounding white space is dropped from both inputs. Resolving a result again, against the
 * document, does not change it.
 *
 * @param base URL of the resource containing the reference, empty for the document, or
 *   `std::nullopt` for a resource whose URL is known not to be hierarchical.
 * @param reference The reference to resolve.
 * @return The resolved URL, or `std::nullopt` when \p reference is relative and \p base is a
 *   non-hierarchical URL such as a `data:` URL.
 */
std::optional<std::string> ResolveUrlReference(std::optional<std::string_view> base,
                                               std::string_view reference);

/**
 * Whether relative references can be resolved against \p url. They cannot for a `data:` URL, which
 * can be megabytes long, so check it once for a resource with many references.
 *
 * @param url URL of the resource.
 */
bool IsHierarchicalUrl(std::string_view url);

/// Total size of the base URLs that the functions of this file read on this thread, once for each
/// read. \ref DocumentUrlMatcher only adds the text that it compares, not a search for a delimiter.
std::uint64_t BaseUrlBytesReadForTesting();

/**
 * Get the URL of the document that \p reference names, in the form that \ref IsSameDocumentUrl
 * compares: resolved against \p base, without the fragment, with a lowercase scheme and host, and
 * with the characters percent-encoded that the URL parser encodes in a path or a query. Existing
 * escapes stay as they are, because `a%2Fb` and `a/b` are different URLs. Resolving the result
 * again does not change it.
 *
 * @param base Result of this function for the resource containing the reference, or empty if its
 *   URL is not known.
 * @param reference The reference.
 * @return The URL, or an empty string if \p reference cannot be resolved.
 */
std::string ResolveDocumentUrl(std::string_view base, std::string_view reference);

/// Longest document URL that \ref IsSameDocumentUrl compares.
inline constexpr std::size_t kMaximumDocumentUrlBytes = 4096;

/// Longest reference that \ref IsSameDocumentUrl compares, with its fragment. A document can have
/// tens of thousands of references, and the whole text of each one is read. A file name of 255
/// bytes, the limit on Linux, is 765 bytes when percent-encoded and fits. On Windows, a
/// percent-encoded name of more than about 110 Chinese or Japanese characters does not fit; the
/// name without encoding does.
inline constexpr std::size_t kMaximumDocumentReferenceBytes = 1024;

/**
 * Finds the references in one resource that name the document, whatever their fragment is. The
 * result is that of resolving a reference with \ref ResolveDocumentUrl and comparing the URLs, but
 * without building the URL: the work for one reference depends on its length and on the part of the
 * document URL that it can change.
 *
 * The document URL is the result of \ref ResolveDocumentUrl. If it is empty, or longer than
 * \ref kMaximumDocumentUrlBytes, no reference matches.
 */
class DocumentUrlMatcher {
public:
  /**
   * For the references in the document itself.
   *
   * @param documentUrl URL of the document.
   */
  explicit DocumentUrlMatcher(std::string_view documentUrl UTILS_LIFETIME_BOUND);

  /**
   * For the references in another resource, such as an imported style sheet.
   *
   * @param documentUrl URL of the document.
   * @param resourceUrl URL of the resource, relative to the document, or `std::nullopt` if relative
   *   references in the resource name nothing.
   */
  DocumentUrlMatcher(std::string_view documentUrl UTILS_LIFETIME_BOUND,
                     std::optional<std::string_view> resourceUrl);

  /// Whether \p reference names the document. False if it is longer than
  /// \ref kMaximumDocumentReferenceBytes.
  bool matches(std::string_view reference) const;

private:
  /// The folder that a part of a path leads to, compared with \ref path_.
  struct Folder {
    std::size_t offset;         ///< Start of the next segment in \ref path_, after a common part.
    std::size_t otherSegments;  ///< Number of segments after the common part.
  };

  Folder rootFolder() const { return {absolute_ ? std::size_t{1} : 0, 0}; }
  bool leaveFolder(Folder& folder) const;
  void enterSegment(Folder& folder, std::string_view segment, bool last) const;
  std::optional<Folder> follow(Folder folder, std::string_view path) const;
  bool matchesOrigin(std::optional<std::string_view> scheme,
                     std::optional<std::string_view> authority) const;
  bool matchesWithoutPath(std::optional<std::string_view> query) const;
  bool matchesPath(std::string_view path) const;
  bool matchesScheme(std::string_view scheme) const;
  bool matchesAuthority(std::optional<std::string_view> authority) const;
  bool matchesQuery(std::optional<std::string_view> query) const;

  /// Parts of the document URL. The path is without the prefix that only keeps it from being read
  /// as something else, such as the `./` of `./a:b.svg`.
  std::optional<std::string_view> scheme_;
  std::optional<std::string_view> authority_;
  std::string_view path_;
  std::optional<std::string_view> query_;
  bool comparable_ = false;  ///< False if no reference matches.
  bool opaque_ = false;      ///< The document URL has no path hierarchy.
  bool absolute_ = false;    ///< The path starts at the root.

  /// Which parts the URL of the resource has in common with that of the document.
  bool sameScheme_ = false;
  bool sameAuthority_ = false;
  bool samePath_ = false;
  bool sameQuery_ = false;
  /// Folder of the resource, or `std::nullopt` if no relative path leads from it to the document.
  std::optional<Folder> folder_;
};

/**
 * Whether \p reference names the document at \p documentUrl, whatever its fragment is. Only this
 * function and \ref DocumentUrlMatcher, which it uses, decide it. URLs that differ in anything
 * else, such as the query, the case of the path or a port that is the default, are different
 * documents, even if a server gives the same file for both.
 *
 * @param documentUrl Result of \ref ResolveDocumentUrl. If it is empty, the result is false.
 *   It is also false for a URL longer than \ref kMaximumDocumentUrlBytes, which bounds the work.
 * @param reference Reference in that document. If it is longer than
 *   \ref kMaximumDocumentReferenceBytes, with its fragment, the result is false, for the same
 *   reason.
 */
bool IsSameDocumentUrl(std::string_view documentUrl, std::string_view reference);

/**
 * Get the relative URL of a file whose directory is unknown, with the characters of its name
 * percent-encoded that have a meaning in a URL. A name with a `:` gets the prefix `./`, because
 * `a:b.svg` alone is a URL with the scheme `a`.
 *
 * @param name File name.
 */
std::string UrlFromFileName(std::string_view name);

/**
 * Get the `file:` URL of a local file, with its name percent-encoded as in \ref UrlFromFileName.
 *
 * @param absolutePath Absolute path without `.` and `..` segments.
 */
std::string FileUrlFromPath(const std::filesystem::path& absolutePath);

}  // namespace donner::svg
