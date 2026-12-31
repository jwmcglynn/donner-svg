#pragma once
/// @file

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/svg/SVGDocumentHandle.h"

namespace donner::svg::components {

class SubDocumentAdmission;

/**
 * Cache for parsed SVG sub-documents referenced by `<image>` or `<use>` elements, or by the `fill`
 * and `stroke` properties.
 *
 * Default sub-document parsing uses \ref ProcessingMode::SecureStatic, which blocks external
 * fetching. Nested data resources also pass shared family admission and bounded cycle checks.
 *
 * This stores \ref SVGDocumentHandle values, which are the same shared internal state used by
 * \ref SVGDocument's by-value facade.
 */
class SubDocumentCache {
public:
  /// Local admission ceilings, also tightening the family when bound to a resource registry.
  /// Entity and parsed-payload admission snapshots include the original root.
  struct Limits {
    size_t maximumDocuments = 64;                 ///< Distinct cached documents.
    size_t maximumParseAttempts = 128;            ///< Parse attempts, including failures.
    size_t maximumAggregateEntities = 32 * 1024;  ///< Root plus cached sub-document entities.
    size_t maximumAggregatePayloadBytes =
        64 * 1024 * 1024;  ///< Root plus cached parsed-payload bytes.
  };

  /// Observed cache size, parse work, and admission failures.
  struct SecurityStats {
    size_t parseAttempts = 0;      ///< Parse attempts charged to this cache.
    size_t documents = 0;          ///< Successfully cached sub-documents.
    size_t entities = 0;           ///< Aggregate entities in cached sub-documents.
    size_t payloadBytes = 0;       ///< Aggregate retained parsed-payload bytes.
    size_t negativeCacheHits = 0;  ///< Negative-cache or reject-all short-circuits.
    bool rejected = false;         ///< Whether an admission limit rejected a request.
  };

  /**
   * Callback type for parsing SVG content into a document. Called by \ref getOrParse when the URL
   * is not cached. Should return an \ref SVGDocumentHandle on success, or `std::nullopt` on
   * failure.
   */
  using ParseCallback = std::function<std::optional<SVGDocumentHandle>(
      const std::vector<uint8_t>& svgContent, ParseWarningSink& warningSink)>;

  /// Right to parse one document, which the limits of the cache and of its families already count.
  /// Threads that parse the same file at the same time share it, so that it counts once. Dropping
  /// it returns the place of the document, but not the attempt to parse it.
  class ParseReservation {
  public:
    /// Content to parse, or null if no thread has set it yet.
    const std::vector<uint8_t>* content() const;
    /// Set the content to parse, for all threads that share the reservation. Call it under write
    /// access, before another thread can get the reservation.
    /// @param content Content of the file, not compressed.
    void setContent(std::vector<uint8_t> content);

  private:
    friend class SubDocumentCache;
    struct State;
    RcString url_;
    std::shared_ptr<State> state_;
  };

  /// Constructor.
  SubDocumentCache() = default;
  /// Create a cache with caller-selected document and parse limits.
  /// @param limits Admission limits for referenced sub-documents.
  explicit SubDocumentCache(Limits limits) : limits_(limits) {}

  /// Destructor.
  ~SubDocumentCache() = default;

  // Non-copyable, movable.
  SubDocumentCache(const SubDocumentCache&) = delete;
  SubDocumentCache& operator=(const SubDocumentCache&) = delete;
  /// Move constructor.
  SubDocumentCache(SubDocumentCache&&) = default;
  /// Move assignment operator.
  SubDocumentCache& operator=(SubDocumentCache&&) = default;

  /**
   * Get a previously cached sub-document, or parse and cache a new one from raw SVG bytes.
   *
   * If the URL is already being loaded (circular reference), returns `std::nullopt`.
   *
   * @param resolvedUrl The resolved URL used as the cache key.
   * @param svgContent Raw SVG document bytes to parse if not already cached.
   * @param parseCallback Callback to parse SVG content into a document.
   * @param warningSink Sink to collect parse warnings.
   * @return Cached document-state handle, or `std::nullopt` on failure.
   */
  std::optional<SVGDocumentHandle> getOrParse(const RcString& resolvedUrl,
                                              const std::vector<uint8_t>& svgContent,
                                              const ParseCallback& parseCallback,
                                              ParseWarningSink& warningSink);

  /**
   * Start to parse a document. For a caller that cannot use \ref getOrParse, because it has to
   * release the access of this document while it parses. If other threads parse the same document
   * at the moment, the result shares their reservation.
   *
   * @param resolvedUrl The resolved URL used as the cache key.
   * @param warningSink Sink to collect warnings.
   * @return Reservation for \ref finishParse, or `std::nullopt` if the URL is cached, or refused by
   * a limit or an earlier failure.
   */
  std::optional<ParseReservation> beginParse(const RcString& resolvedUrl,
                                             ParseWarningSink& warningSink);

  /**
   * Add a document that was parsed after \ref beginParse.
   *
   * @param reservation Result of \ref beginParse.
   * @param document Parsed document, or `std::nullopt` if it could not be parsed.
   * @return Cached document-state handle, or `std::nullopt` on failure. It is another document than
   *   \p document if another caller added one for the same URL first.
   */
  std::optional<SVGDocumentHandle> finishParse(ParseReservation reservation,
                                               std::optional<SVGDocumentHandle> document);

  /// The cached documents, in no particular order.
  std::vector<SVGDocumentHandle> documents() const;

  /**
   * Get a previously cached sub-document by URL.
   *
   * @param resolvedUrl The resolved URL to look up.
   * @return Cached document-state handle, or `std::nullopt` if not found.
   */
  std::optional<SVGDocumentHandle> get(const RcString& resolvedUrl) const;

  /// Return true if a document is cached for the URL, without checking whether it may be used.
  bool contains(const RcString& resolvedUrl) const { return cache_.contains(resolvedUrl); }

  /// Record a failed fetch or parse so the URL is not retried.
  void rememberFailure(const RcString& resolvedUrl);

  /// The same for a URL that a limit refused.
  void rememberRefusal(const RcString& resolvedUrl);

  /// Tell the cache that a limit stopped the parse that ends next. If that gives no document, the
  /// URL counts as refused by a limit.
  void noteLimitInParse() { limitInParse_ = true; }

  /// Whether a limit is the reason that the last request for a URL gave no document. A file that
  /// does not exist or cannot be parsed is not refused. A cached document is only withheld by a
  /// limit.
  /// @param resolvedUrl URL whose last request failed.
  bool isRefusedByLimit(const RcString& resolvedUrl) const;

  /// Return true when the URL has a negative cache entry.
  bool isRejected(const RcString& resolvedUrl) const;

  /// Give the next parse of each file its own reservation, because the content of files can be
  /// different now. Reservations that threads already hold stay valid.
  void endReservationSharing();

  /// Clear failed-URL entries when the application replaces its resource loader.
  void clearFailures();

  /// Returns true if the given URL is currently being loaded (for recursion detection).
  bool isLoading(const RcString& resolvedUrl) const;

  /// Returns the number of cached sub-documents.
  size_t size() const { return cache_.size(); }

  /// Include root-document entities in the aggregate retained-node envelope.
  void setRootEntityCount(size_t count) { rootEntityCount_ = count; }

  /// Include root-document parsed payload in the aggregate retained-payload envelope.
  void setRootPayloadBytes(size_t count) { rootPayloadBytes_ = count; }

  /// Bind production resource admission to this registry and its requesting families.
  /// @param registry Registry owning this cache.
  bool bindFamily(Registry& registry);

  /// Current parse, cache, and rejection counters.
  const SecurityStats& securityStats() const { return securityStats_; }

  /// \ref SubDocumentAdmission::fingerprint of \p document, or empty when unbound.
  /// @param document A document this cache admitted.
  std::vector<uint64_t> admissionFingerprint(const SVGDocumentHandle& document) const;

  /// Number of times an already cached document was re-admitted to the resource family, which
  /// walks its whole retained resource graph.
  size_t cachedDocumentAdmissions() const { return cachedDocumentAdmissions_; }

  /// Number of calls of \ref bindFamily, each of which walks everything that the registry retains.
  size_t familyBinds() const { return familyBinds_; }

private:
  friend class SubDocumentAdmission;
  std::shared_ptr<SubDocumentAdmission> admission_;
  bool familyBound_ = false;

  static constexpr size_t kMaximumRejectedEntries = 256;

  bool acceptsCachedDocument(const SVGDocumentHandle& document) const;
  bool admissionAvailable() const;
  bool candidateFits(size_t entityCount, size_t payloadBytes) const;

  /// Cached sub-documents keyed by resolved URL.
  std::unordered_map<RcString, SVGDocumentHandle> cache_;

  /// URLs currently being loaded, used to detect circular references.
  std::unordered_set<RcString> loading_;

  /// Reservations of documents that other threads may parse at the moment.
  std::unordered_map<RcString, std::weak_ptr<ParseReservation::State>> reservations_;

  /// URLs whose fetch or parse failed.
  std::unordered_set<RcString> rejected_;

  /// Whether a limit stopped the parse that ends next, see \ref noteLimitInParse.
  bool limitInParse_ = false;

  /// The \ref rejected_ URLs that a limit refused.
  std::unordered_set<RcString> refusedByLimit_;

  /// True after the bounded negative cache fills, rejecting every uncached URL.
  bool rejectAll_ = false;

  Limits limits_;
  SecurityStats securityStats_;
  size_t rootEntityCount_ = 0;
  size_t rootPayloadBytes_ = 0;
  mutable size_t cachedDocumentAdmissions_ = 0;
  size_t familyBinds_ = 0;
};

}  // namespace donner::svg::components
