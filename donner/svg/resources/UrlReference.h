#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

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
/// read.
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

/// Longest reference and longest document URL that \ref IsSameDocumentUrl compares.
inline constexpr std::size_t kMaximumDocumentReferenceBytes = 4096;

/**
 * Whether \p reference names the document at \p documentUrl, whatever its fragment is. This is the
 * only place that decides it. URLs that differ in anything else, such as the query, the case of the
 * path or a port that is the default, are different documents, even if a server gives the same file
 * for both.
 *
 * @param documentUrl Result of \ref ResolveDocumentUrl. If it is empty, the result is false.
 * @param reference Reference in that document. If it or \p documentUrl is longer than
 *   \ref kMaximumDocumentReferenceBytes, the result is false, which bounds the work.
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
