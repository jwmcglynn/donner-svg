#pragma once
/// @file

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/EcsRegistry_fwd.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/Vector2.h"
#include "donner/base/VectorMap.h"
#include "donner/base/VectorSet.h"
#include "donner/css/FontFace.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/LottieImage.h"
#include "donner/svg/components/resources/SubDocumentCache.h"
#include "donner/svg/core/ProcessingMode.h"
#include "donner/svg/core/SvgViewSpec.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/resources/UrlLoader.h"

namespace donner::svg::components {

/// Decides whether a `src` entry that holds bytes is a font. The caller of the resource manager
/// supplies it, so that loading resources does not depend on the text code.
using FontSourceCheck = std::function<FontSourceVerdict(const css::FontFaceSource&)>;

/**
 * Resource manager, which handles loading resources from URLs and caching results.
 */
class ResourceManagerContext {
public:
  /// Default aggregate byte budget for raw and decoded document resources.
  static constexpr size_t kDefaultMaximumAggregateResourceSize = 64 * 1024 * 1024;

  /// Maximum number of application resource-loader calls for one document.
  static constexpr size_t kMaximumResourceFetchAttempts = 256;

  /// Default number of unique external resource callbacks allowed per document.
  static constexpr size_t kDefaultMaximumExternalFetchAttempts = kMaximumResourceFetchAttempts;

  /// Maximum stylesheet-provided font faces retained by one untrusted document.
  static constexpr size_t kMaximumStylesheetFontFaces = 1024;

  /// External resource fetch attempts, cache use, and limit state.
  struct FetchSecurityStats {
    size_t attempts = 0;     ///< Fetch attempts charged against the document limit.
    size_t cacheHits = 0;    ///< Requests answered by cached positive or failed outcomes.
    size_t cachedBytes = 0;  ///< Cumulative response bytes admitted to the cache.
    bool rejected = false;   ///< Whether URL validation or a fetch budget rejected a request.
  };
  /// Constructor.
  explicit ResourceManagerContext(
      Registry& registry,
      size_t maximumAggregateResourceSize = kDefaultMaximumAggregateResourceSize,
      size_t maximumExternalFetchAttempts = kDefaultMaximumExternalFetchAttempts);

  /**
   * Load resources such as images. Note that this doesn't issue network calls directly, but relies
   * on the user's application to handle callbacks for loading URLs and returning their contents.
   *
   * The `src` entries of an `@font-face` rule are loaded in order, up to the first one that is a
   * font.
   *
   * @param warningSink Sink to collect warnings.
   * @param checkFont Decides whether a loaded `src` entry is a font.
   */
  void loadResources(ParseWarningSink& warningSink, const FontSourceCheck& checkFont);

  /**
   * Load what a query that depends on fonts needs, without calling the application while this
   * thread holds write access to a document in \ref ThreadingMode::ConcurrentDom.
   *
   * Without that access this is \ref loadResources. With it, only fonts are loaded. Images stay
   * pending until the document is prepared for rendering, also images in data URLs. Loading stops
   * at the first font that the application would have to fetch.
   *
   * @param warningSink Sink to collect warnings.
   * @param checkFont Decides whether a loaded `src` entry is a font.
   * @return False if a font stays pending because the application would have to fetch it.
   */
  bool loadResourcesForFontQuery(ParseWarningSink& warningSink, const FontSourceCheck& checkFont);

  /// Result of fetching one external URL outside document access.
  using FetchedExternalResource = std::variant<std::vector<uint8_t>, ResourceLoaderError>;

  /// One external URL queued for prefetch outside document access.
  struct PendingExternalUrl {
    std::string url;                  ///< Validated external URL to fetch.
    bool isStylesheetImport = false;  ///< True when requested for a CSS `@import`.
  };

  /// Batch of external URLs to fetch without holding document access.
  struct PendingExternalFetches {
    /// Kept alive by shared ownership so a concurrent \ref setResourceLoader cannot free it.
    std::shared_ptr<ResourceLoaderInterface> loader;
    uint64_t cacheGeneration = 0;  ///< \ref cacheGeneration when collected.
    /// Per-response byte limit enforced immediately during \ref fetchPendingExternalResources.
    size_t maximumResourceSize = UrlLoader::kDefaultMaximumResourceSize;
    /// Cumulative remaining aggregate bytes enforced during \ref fetchPendingExternalResources.
    size_t remainingBytes = 0;
    /// Remaining external fetch attempts enforced during \ref fetchPendingExternalResources.
    size_t remainingAttempts = 0;
    /// True when \ref collectPendingExternalFetches reserved \c urls.size() attempts from
    /// \ref remainingResourceFetchAttempts_.
    bool attemptsReserved = false;
    std::vector<PendingExternalUrl> urls;  ///< Deduplicated URLs to fetch.
  };

  /**
   * Collect external resource URLs that are not yet in the external fetch cache and reserve one
   * fetch attempt per collected URL from \ref remainingResourceFetchAttempts_.
   * Caller must hold document write access (or be single-threaded).
   *
   * Because attempts are reserved before releasing document access, concurrent prefetches cannot
   * exceed the per-document attempt limit and discarded/cancelled fetches never refund loader
   * calls that already ran. Callers that abort before calling every URL may return only the
   * unattempted count via \ref releaseUnusedFetchAttempts.
   *
   * For queued `@font-face` rules, scans past `data:` sources and negatively cached external URLs
   * so fallback external sources are prefetched without eagerly fetching behind valid cached bytes.
   *
   * @param includeImages Include pending `<image>` URLs, and files that paint missed, see
   *   \ref hasMissedPaintServers.
   * @param includeStylesheetImports Include pending CSS `@import` URLs, including nested imports
   *   discoverable from data URLs or already-cached stylesheets without mutating document state.
   * @param includeFonts Include the next uncached external source of each queued `@font-face`.
   * @param extraExternalUrls Additional external URLs (for example, external `<use>` references)
   *   to include if uncached and valid.
   */
  PendingExternalFetches collectPendingExternalFetches(
      bool includeImages, bool includeStylesheetImports, bool includeFonts,
      std::span<const std::string_view> extraExternalUrls = {}) const;

  /**
   * Fetch URLs in \p pending using \p pending.loader without touching document state.
   * Call with no document access held.
   *
   * Enforces \ref PendingExternalFetches::maximumResourceSize, cumulative
   * \ref PendingExternalFetches::remainingBytes (discarding oversized responses immediately and
   * stopping once exhausted), and \ref PendingExternalFetches::remainingAttempts. Multiple threads
   * may call `ResourceLoaderInterface::fetchExternalResource()` concurrently without holding
   * document access; callers replacing the loader via \ref setResourceLoader() in
   * \ref ThreadingMode::ConcurrentDom must hold document write access while in-flight fetches
   * remain memory-safe via shared ownership.
   *
   * @param pending Batch collected under document write access.
   * @param shouldCancel Optional cancellation callback polled before each fetch. When triggered,
   *   returns an empty vector immediately.
   * @param attemptedCount Optional output receiving the exact number of
   *   `ResourceLoaderInterface::fetchExternalResource()` calls invoked before returning or
   *   cancelling.
   */
  static std::vector<std::pair<std::string, FetchedExternalResource>> fetchPendingExternalResources(
      const PendingExternalFetches& pending, const std::function<bool()>& shouldCancel = {},
      size_t* attemptedCount = nullptr);

  /**
   * Settle reserved prefetch attempts for a batch once `fetchPendingExternalResources()` finishes.
   * Caller must hold document write access (or be single-threaded).
   *
   * Returns only unattempted reservations to \ref remainingResourceFetchAttempts_ and always
   * clears \p unusedAttempts + \p executedAttempts from the in-flight reservation count. Never
   * pass executed loader calls in \p unusedAttempts (even if cached concurrently or discarded on
   * cancellation). Stale generations are ignored.
   *
   * @param cacheGeneration Generation from the matching \ref PendingExternalFetches.
   * @param unusedAttempts Number of reserved URLs for which the loader was never invoked.
   * @param executedAttempts Number of reserved URLs for which the loader was invoked.
   */
  void releaseUnusedFetchAttempts(uint64_t cacheGeneration, size_t unusedAttempts,
                                  size_t executedAttempts = 0);

  /**
   * Commit results from \ref fetchPendingExternalResources into the external fetch cache,
   * applying the same generation, attempt, and aggregate byte limits as \ref loadResources.
   * All admitted positive entries charge \ref remainingResourceBytes_ immediately so cached bytes
   * cannot exceed the document budget across any resource kind.
   * Caller must hold document write access (or be single-threaded).
   *
   * @param cacheGeneration Generation from the matching \ref PendingExternalFetches.
   * @param entries Matching \ref PendingExternalFetches::urls metadata.
   * @param fetched URL/result pairs returned by \ref fetchPendingExternalResources.
   * @param attemptsReserved True when \ref collectPendingExternalFetches already decremented
   *   \ref remainingResourceFetchAttempts_ for this batch.
   */
  void commitFetchedExternalResources(
      uint64_t cacheGeneration, std::span<const PendingExternalUrl> entries,
      std::vector<std::pair<std::string, FetchedExternalResource>> fetched,
      bool attemptsReserved = false);

  /// An SVG file that the application parses while no document access is held.
  struct PendingSvgFile {
    /// Parser of the application, shared so that a concurrent \ref setSvgParseCallback cannot free
    /// it.
    std::shared_ptr<const SubDocumentCache::ParseCallback> parse;
    uint64_t cacheGeneration = 0;                    ///< \ref cacheGeneration when collected.
    SubDocumentCache::ParseReservation reservation;  ///< Content, and its place in the cache.
    /// ID of the view that the document displays, or empty.
    RcString viewId;
    std::optional<SvgViewSpec> viewSpec;  ///< View that the document displays instead.
    std::string externalUseUrl;           ///< URL of a file for a `<use>` element, otherwise empty.
    RcString paintServerHref;             ///< Reference of a `fill` or `stroke`, otherwise empty.

    std::optional<SVGDocumentHandle> document;  ///< Result of \ref parseSvgFile.
    ParseWarningSink warnings;                  ///< Warnings of \ref parseSvgFile.
  };

  /**
   * Load the images, the external documents of `<use>` elements, and the documents that \ref
   * deferPaintServerDocument recorded, whose content is available without the application, up to
   * the first SVG file that the application has to parse. Does nothing if the library parses SVG
   * files, because its parser may run under write access.
   *
   * The result is charged to the limits of the document. Pass it to \ref parseSvgFile and
   * \ref commitSvgFile, and repeat this until it returns no file.
   *
   * Caller must hold document write access (or be single-threaded).
   *
   * @param externalUseUrls URLs of the external documents that `<use>` elements refer to.
   * @param warningSink Sink to collect warnings.
   * @return The file to parse next, or `std::nullopt` if there is none.
   */
  std::optional<PendingSvgFile> collectPendingSvgFile(
      std::span<const std::string_view> externalUseUrls, ParseWarningSink& warningSink);

  /**
   * Parse \p file with the parser of the application. Call with no document access held.
   *
   * @param file Result of \ref collectPendingSvgFile, which receives the document.
   */
  static void parseSvgFile(PendingSvgFile& file);

  /**
   * Make the document of \p file available to all references to it. Does nothing if the loader, the
   * parser or the processing mode changed since the file was collected.
   *
   * Caller must hold document write access (or be single-threaded).
   *
   * @param file File after \ref parseSvgFile.
   * @param warningSink Sink for the warnings of the parser.
   */
  void commitSvgFile(PendingSvgFile file, ParseWarningSink& warningSink);

  /**
   * Set the user-supplied \ref ResourceLoaderInterface which handles loading URLs and returning
   * their contents.
   *
   * In \ref ThreadingMode::ConcurrentDom, callers must hold document write access. Any in-flight
   * prefetch started before the replacement remains memory-safe via shared ownership, and its
   * stale results are discarded on commit.
   *
   * @param loader Resource loader interface, which will be held until overridden. Call this API
   * again with \c nullptr to unset.
   */
  void setResourceLoader(std::unique_ptr<ResourceLoaderInterface>&& loader);

  /// Return external callback/cache resource-limit accounting.
  const FetchSecurityStats& fetchSecurityStats() const { return fetchSecurityStats_; }

  /**
   * Set the processing mode for this document. In secure modes (\ref ProcessingMode::SecureStatic,
   * \ref ProcessingMode::SecureAnimated), external resource loading is disabled per SVG2 §2.7.1.
   *
   * @param mode Processing mode to set.
   */
  void setProcessingMode(ProcessingMode mode) {
    if (processingMode_ != mode) {
      processingMode_ = mode;
      startCacheGeneration();
    }
  }

  /// Identity of the resource loader, processing mode and SVG parse callback for derived caches.
  uint64_t cacheGeneration() const { return cacheGeneration_; }

  /// A number that changes with \ref cacheGeneration, and when a paint server in another document
  /// was loaded or prepared after a pass had left it out.
  uint64_t contentGeneration() const { return std::max(cacheGeneration_, paintServerGeneration_); }

  /// Current processing policy, shared with non-resource document systems.
  ProcessingMode processingMode() const { return processingMode_; }

  /// Shared snapshot of the installed resource loader, safe to invoke after releasing document
  /// access.
  std::shared_ptr<ResourceLoaderInterface> loaderSnapshot() const { return loader_; }

  /**
   * Set the callback used to parse SVG content into sub-documents. This is called when an
   * `<image>` element references an SVG file. The callback is injected to avoid circular
   * build dependencies between the component layer and `SVGParser`.
   *
   * @param callback Callback that parses SVG bytes into an \ref SVGDocumentHandle.
   */
  void setSvgParseCallback(SubDocumentCache::ParseCallback callback) {
    svgParseCallback_ =
        std::make_shared<const SubDocumentCache::ParseCallback>(std::move(callback));
    svgParseCallbackIsBuiltIn_ = false;
    startCacheGeneration();
  }

  /**
   * Mark the current SVG parse callback as the library's own parser, which runs no application code
   * apart from the consumer of a streaming warning sink. It may then run while this thread holds
   * the document's write access. Replacing the callback clears the mark.
   */
  void markSvgParseCallbackBuiltIn() { svgParseCallbackIsBuiltIn_ = true; }

  /// Whether this thread runs the SVG parse callback of any document, which parses an image.
  static bool IsInSvgParseCallback();

  /// Tell the document whose SVG parse callback this thread runs that a limit stops the parse. If
  /// the callback gives no document, the image then counts as refused and not as broken. Does
  /// nothing outside such a callback.
  static void NoteLimitInSvgParseCallback();

  /// Whether the SVG parse callback is the library's own parser.
  bool svgParseCallbackIsBuiltIn() const { return svgParseCallbackIsBuiltIn_; }

  /**
   * Set the callback used to parse Lottie content (`.json` or `.lottie`) referenced by `<image>`
   * elements. Injected to keep resource loading decoupled from the opt-in `//donner/lottie`
   * library.
   *
   * @param callback Callback that parses raw Lottie bytes into a \ref LottieImageInstance.
   */
  void setLottieParseCallback(LottieParseCallback callback) {
    lottieParseCallback_ = std::move(callback);
    lottieParseCallbackIsBuiltIn_ = false;
    cacheGeneration_ = NextCacheGeneration();
  }

  /// Mark the current Lottie parse callback as the library's own built-in parser.
  void markLottieParseCallbackBuiltIn() { lottieParseCallbackIsBuiltIn_ = true; }

  /// Whether the Lottie parse callback is the library's own parser.
  bool lottieParseCallbackIsBuiltIn() const { return lottieParseCallbackIsBuiltIn_; }

  /**
   * Load an external SVG document by URL, for use by `<use>` elements referencing external files.
   * The document is cached in the \\ref SubDocumentCache.
   *
   * @param url URL of the external SVG to load.
   * @param warningSink Sink to collect warnings.
   * @return Parsed document handle, or `std::nullopt` on failure.
   */
  std::optional<SVGDocumentHandle> loadExternalSVG(std::string_view url,
                                                   ParseWarningSink& warningSink);

  /**
   * Load an external SVG document like \ref loadExternalSVG, admitting each URL at most once per
   * admission pass. A later request for an admitted URL reuses that admission while the loader
   * and \ref SubDocumentCache::admissionFingerprint are unchanged: the document's size, the
   * families of this document and of the admitted one, and their limits. A nested document of the
   * admitted one that grew or changed families is only re-checked when the next pass starts. A full
   * render-tree rebuild starts a new pass with \ref beginExternalSVGAdmissionPass. Only successful
   * loads are reused; a failed one goes through \ref loadExternalSVG again, which applies its own
   * negative cache. Admitted documents stay referenced here until the next pass starts.
   *
   * @param url URL of the external SVG to load.
   * @param warningSink Sink to collect warnings.
   * @return Parsed document handle, or `std::nullopt` on failure.
   */
  std::optional<SVGDocumentHandle> loadAdmittedExternalSVG(std::string_view url,
                                                           ParseWarningSink& warningSink);

  /// Whether a limit is the reason that \ref loadExternalSVG gave no document for \p url. A missing
  /// file, a parse error and a processing mode without external files are not limits. Ask directly
  /// after the request.
  /// @param url URL whose last request failed.
  bool isExternalSVGRefused(std::string_view url) const;

  /// Start a new admission pass for \ref loadAdmittedExternalSVG: every URL is admitted again.
  /// Call this at the start of each full render-tree rebuild.
  void beginExternalSVGAdmissionPass() { admittedExternalSvgs_.clear(); }

  /// Start a new pass for \ref loadPaintServerDocument. Call this at the start of each pass that
  /// instantiates the render tree.
  void beginPaintServerPass() {
    paintServerCachePrepared_ = false;
    paintServerFilesUsed_ = false;
    missedPaintServers_.clear();
  }

  /**
   * Whether the document of a paint server must be loaded after the current pass. This is so if it
   * needs the resource loader, or an SVG parse callback that is not built in. Records the reference
   * in that case.
   *
   * @param reference Reference to a `data:` URL or to another file.
   */
  bool deferPaintServerDocument(const Reference& reference);

  /// Whether \ref deferPaintServerDocument recorded anything in the current pass. \ref
  /// collectPendingExternalFetches collects the files among it, and \ref collectPendingSvgFile the
  /// documents for the parser of the application. Committing one invalidates the rendering
  /// instances.
  bool hasMissedPaintServers() const { return !missedPaintServers_.empty(); }

  /// Get the references that the current pass recorded, and forget them. Returns none while this
  /// thread holds write access, because nothing can be loaded then.
  std::vector<Reference> takeMissedPaintServers();

  /// Whether the parser belongs to the application, and must wait until the document is not locked.
  bool isParserBlockedByWriteAccess() const;

  /// Whether computing the styles and the layout of this document can call the parser of the
  /// application, because an image is not loaded yet.
  bool canCallParserForImages() const;

  /// Change \ref contentGeneration, because paint can look different now.
  void markPaintServersLoaded() { paintServerGeneration_ = NextCacheGeneration(); }

  /**
   * Parse the document that \p reference names, for a paint server that it defines. The document
   * counts against the same limits as the files of images and `<use>` elements, and a URL that
   * failed is not tried again. An `<image>` or `<use>` of the same URL has its own document, since
   * its viewport is another one: the cache key here is the URL with an empty fragment, which no
   * image or view uses. The fetched bytes are shared, so the loader gets each URL once.
   *
   * Nothing is requested for a `data:` URL, so it works in every processing mode and without a
   * resource loader. The secure modes refuse a file, also one that was fetched before.
   *
   * Loading a document again does not repeat its admission while \ref
   * SubDocumentCache::admissionFingerprint is unchanged. All calls in one pass share one \ref
   * SubDocumentCache::bindFamily, and a URL that already failed needs none.
   *
   * @param reference Reference to a `data:` URL or to another file.
   * @param warningSink Receives a warning for each URL that cannot be used, and a single one for
   *   all URLs past the limits.
   * @return Parsed document handle, or `std::nullopt` on failure.
   */
  std::optional<SVGDocumentHandle> loadPaintServerDocument(const Reference& reference,
                                                           ParseWarningSink& warningSink);

  /// Whether a limit is the reason that \ref loadPaintServerDocument gave no document. A missing
  /// file, and data that cannot be decoded or parsed, are not limits. Ask directly after the
  /// request.
  /// @param reference Reference whose last request failed.
  bool isPaintServerDocumentRefused(const Reference& reference) const;

  /**
   * Resolve and load the `@import` rules of every author stylesheet in the document, storing the
   * imported stylesheets on each \ref StylesheetComponent in cascade order.
   *
   * Imports are fetched only through the application's \ref ResourceLoaderInterface, sharing the
   * external-fetch cache, fetch-attempt limit, and aggregate byte budget used by images, fonts,
   * and external SVG documents; `data:` URLs are decoded without the loader. With no loader, or in
   * secure processing modes, external imports are diagnosed and ignored without any fetch. One
   * pass is additionally bounded by \ref StylesheetImportBudget for depth, import count, bytes,
   * and parsed size. Stylesheets already resolved for the current \ref cacheGeneration are not
   * reloaded, except after \ref invalidateStylesheetImports.
   *
   * The resource loader runs during this call, so it must not be called while document write
   * access is held.
   *
   * @param warningSink Sink to collect warnings, mapped to the importing `<style>` source.
   * @return True if any stylesheet's imported rules were (re)loaded, so styles must be recomputed.
   */
  bool loadStylesheetImports(ParseWarningSink& warningSink);

  /**
   * Let the next \ref loadStylesheetImports read all imports again, because the document URL
   * changed, which decides what a `url()` value in them names. The import URLs that the loader gets
   * do not depend on the document URL, so files in the external-fetch cache are not fetched again.
   */
  void invalidateStylesheetImports() { importRootsChanged_ = true; }

  /**
   * Get the size of an image resource for an entity, if it has one and successfully loaded.
   *
   * @param entity Entity to get the image size for.
   */
  std::optional<Vector2i> getImageSize(Entity entity) const;

  /**
   * Load any unloaded inline (`data:`) `<image>` resources without invoking any external
   * \ref ResourceLoaderInterface callback.
   */
  void loadInlineImageResources();

  /**
   * Add a list of \ref css::FontFace objects to be loaded.
   *
   * Registration is idempotent. The style pass re-announces every stylesheet's `@font-face` rules
   * on each recompute, so a declaration already registered is not stored a second time; it is only
   * re-queued for loading, which retries a source that has not resolved yet and does nothing for
   * one that has. Storing duplicates instead would re-fetch each URL and re-wrap its bytes in a
   * fresh buffer every recompute, which in turn gives the font layer a new identity for a font
   * that never changed.
   *
   * @param fontFaces Font faces to load.
   */
  void addFontFaces(std::span<const css::FontFace> fontFaces);

  /**
   * Get all registered `@font-face` declarations.
   */
  const std::vector<css::FontFace>& fontFaces() const { return fontFaces_; }
  /// Admit an applicable stylesheet face and return its index, or nullopt on refusal.
  std::optional<std::size_t> registerStylesheetFontFace(const css::FontFace& face);

  /**
   * Forget the stylesheet faces that are not in \p used, to make room for others. This changes the
   * indexes into \ref fontFaces and discards \ref layeredFontFaceOrder.
   *
   * @param used Indexes of the faces to keep, besides the ones from \ref addFontFaces.
   * @return True if any face was removed.
   */
  bool removeUnusedStylesheetFontFaces(std::span<const std::size_t> used);

  /// Install active document faces in ascending cascade precedence.
  void setLayeredStylesheetFontOrder(std::vector<std::size_t> authorOrder,
                                     std::optional<std::uint64_t> documentRevision);

  /// A repeated text query can reuse the live attachment and stylesheet order at this revision.
  bool hasLayeredFontOrderFor(std::uint64_t documentRevision) const {
    return layeredFontOrderRevision_ == documentRevision;
  }

  /// Programmatic and active ranked stylesheet faces, as indexes into fontFaces().
  const std::optional<std::vector<std::size_t>>& layeredFontFaceOrder() const {
    return layeredFontFaceOrder_;
  }
  /// Font faces still awaiting loading or registration.
  size_t pendingFontFaceCount() const { return fontFaceIndexesToLoad_.size(); }
  /// Whether stylesheet font-face registration exceeded its document limit.
  bool stylesheetFontFaceLimitRejected() const { return stylesheetFontFaceLimitRejected_; }
  /// Current stylesheet font-face count exposed to tests.
  size_t stylesheetFontFaceCountForTesting() const { return stylesheetFontFaceCount_; }

private:
  friend class ResourceManagerContextTestPeer;

  /// Get the content of the SVG file at \p url from the loader or from the cache of fetched files.
  /// @param url URL of the file.
  /// @param charged Receives the number of bytes that this charged to the document.
  std::variant<std::vector<uint8_t>, UrlLoaderError> fetchSvgFile(std::string_view url,
                                                                  size_t& charged);

  /// Whether the processing mode and the loader allow other SVG files.
  bool canLoadExternalSvgFiles() const;

  /// Whether a paint server may come from \p url, which can be a file or a `data:` URL. If not,
  /// warns once for each \ref cacheGeneration.
  bool mayUsePaintServerUrl(const RcString& url, ParseWarningSink& warningSink);

  /// Whether the loader has to be asked for the file at \p url, and may be.
  bool needsPaintServerRequest(const RcString& url) const;

  /// Parse the document in \p url and cache it as \p key, see \ref loadPaintServerDocument.
  std::optional<SVGDocumentHandle> parsePaintServerDocument(const RcString& url,
                                                            const RcString& key,
                                                            ParseWarningSink& warningSink);

  /// Get the content of \p url for \ref parsePaintServerDocument, or warn that there is none.
  std::optional<std::vector<uint8_t>> readPaintServerDocument(const RcString& url,
                                                              const RcString& key,
                                                              ParseWarningSink& warningSink);

  /// Collect the next recorded document of a paint server that the application has to parse, for
  /// \ref collectPendingSvgFile.
  std::optional<PendingSvgFile> collectPendingPaintServer(ParseWarningSink& warningSink);

  /// Remember that the document that \p reference names cannot be used, and warn if the reason is a
  /// limit or an unescaped '#'.
  void rememberPaintServerFailure(const Reference& reference, ParseWarningSink& warningSink);

  /// Make the next pass update everything that was drawn with the fallback of a paint server.
  void invalidatePaintServerInstances();

  /// Call \ref warnAboutPaintServerLimit if a limit of \p cache or the limit on resource bytes is
  /// reached. Returns whether one is.
  bool warnIfPaintServerLimitReached(const SubDocumentCache& cache, ParseWarningSink& warningSink);

  /// Warn, once for this document, that paint servers in other documents exceed a resource limit.
  void warnAboutPaintServerLimit(ParseWarningSink& warningSink);

  static uint64_t NextCacheGeneration();
  uint64_t cacheGeneration_ = NextCacheGeneration();

  /// Change \ref cacheGeneration, and let no new parse share the content of one in progress.
  void startCacheGeneration();

  void onStylesheetDestroy(Registry& registry, Entity entity);

  /// Author stylesheets that apply and have imports, in the order their imports are loaded.
  std::vector<Entity> importingStylesheets() const;

  /// True when unreserved attempts hit 0 solely because other prefetch batches are in flight and
  /// \p url still needs the external loader.
  bool hasDeferredInFlightFetch(std::string_view url) const;

  /// \ref loadExternalSVG, which stops at a file that the application has to parse if \p pending is
  /// not null, and stores the file there.
  std::optional<SVGDocumentHandle> loadExternalSVG(std::string_view url,
                                                   std::optional<PendingSvgFile>* pending,
                                                   ParseWarningSink& warningSink);

  /// Fetch one resolved stylesheet import through the guarded, budgeted, caching loader.
  std::variant<UrlLoader::Result, RcString> fetchStylesheetImport(std::string_view url,
                                                                  size_t maximumBytes);

  /**
   * Get the \ref LoadedImageComponent for an entity. This will synchronously load the image if it
   * hasn't been loaded yet.
   *
   * @return The \ref LoadedImageComponent for the entity, or \c nullptr if the image couldn't be
   * loaded.
   */
  const LoadedImageComponent* getLoadedImageComponent(Entity entity) const;

  /// Reference to the registry containing the render tree.
  Registry& registry_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)

  /// A user-supplied handler interface which handles loading URLs based on application-specific
  /// logic.
  std::shared_ptr<ResourceLoaderInterface> loader_;

  /// All registered `@font-face` declarations (persistent, for FontRegistry resolution).
  std::vector<css::FontFace> fontFaces_;

  /// Identity of each registered declaration, as it was when first registered, to its index in
  /// \ref fontFaces_. Keyed on the declaration as announced rather than as stored, because URL
  /// sources are rewritten in place once their bytes resolve.
  VectorMap<std::string, size_t> fontFaceIndexByIdentity_;

  /// Indexes into \ref fontFaces_ for font faces with URL sources that need hydration.
  std::vector<size_t> fontFaceIndexesToLoad_;
  std::vector<bool> fontFaceQueued_;

  void queueFontFace(std::size_t index);
  /**
   * Load the queued font faces and empty the queue.
   *
   * @param loader Loader for external fonts.
   * @param onlyFetched If true, stop at the first external font that is not in
   *   \ref externalFetchCache_ and keep the queue.
   * @param checkFont Decides whether a loaded `src` entry is a font.
   * @param warningSink Sink to collect warnings.
   * @return False if it stopped at an external font.
   */
  bool loadPendingFontFaces(ResourceLoaderInterface& loader, bool onlyFetched,
                            const FontSourceCheck& checkFont, ParseWarningSink& warningSink);

  std::vector<std::size_t> programmaticFontFaces_;
  std::optional<std::vector<std::size_t>> layeredFontFaceOrder_;
  std::optional<std::uint64_t> layeredFontOrderRevision_;
  size_t stylesheetFontFaceCount_ = 0;

  /// Set when a stylesheet is destroyed, so the next import pass redistributes the import budget,
  /// and by \ref invalidateStylesheetImports.
  bool importRootsChanged_ = false;
  /// Stylesheets whose imports counted toward the import budget in the last import pass.
  std::vector<Entity> importRoots_;
  bool stylesheetFontFaceLimitRejected_ = false;

  /// Processing mode for this document.
  ProcessingMode processingMode_ = ProcessingMode::DynamicInteractive;

  /// Callback to parse SVG content into sub-documents (injected to avoid circular deps).
  /// Never null, but the function can be empty.
  std::shared_ptr<const SubDocumentCache::ParseCallback> svgParseCallback_ =
      std::make_shared<const SubDocumentCache::ParseCallback>();

  /// Whether \ref svgParseCallback_ is the library's own parser. An application's callback must not
  /// run while the document is locked.
  bool svgParseCallbackIsBuiltIn_ = false;

  /// Callback to parse Lottie content into immutable animation handles.
  LottieParseCallback lottieParseCallback_;

  /// Whether \ref lottieParseCallback_ is the library's own parser.
  bool lottieParseCallbackIsBuiltIn_ = false;

  /// Remaining raw and decoded resource bytes available to this document.
  mutable size_t remainingResourceBytes_;

  /// Bounded negative cache for image fetch, parse, and decode failures.
  mutable VectorSet<RcString> failedImageUrls_;

  /// The \ref failedImageUrls_ that a limit refused.
  mutable VectorSet<RcString> refusedImageUrls_;

  /// Configured per-document cap on external fetch calls (upper bound for unused refunds).
  size_t maximumResourceFetchAttempts_;

  /// Remaining application fetch calls before external loading latches closed.
  mutable size_t remainingResourceFetchAttempts_;

  /// Reserved attempts held by in-flight prefetch batches that have not yet settled.
  mutable size_t inFlightReservedFetchAttempts_ = 0;

  using CachedFetchResult = std::variant<std::vector<uint8_t>, ResourceLoaderError>;

  /// Positive and negative external fetch cache, shared by images, fonts, and subdocuments.
  mutable VectorMap<std::string, CachedFetchResult> externalFetchCache_;

  /// Raw byte counts already deducted from \ref remainingResourceBytes_ when prefetched entries
  /// were committed to \ref externalFetchCache_, credited back once on first non-import load.
  mutable VectorMap<std::string, size_t> prechargedExternalBytes_;

  /// An SVG document, with what its admission depended on.
  struct AdmittedDocument {
    SVGDocumentHandle document;    ///< The admitted document.
    uint64_t cacheGeneration = 0;  ///< \ref cacheGeneration when it was admitted.
    /// \ref SubDocumentCache::admissionFingerprint when it was admitted.
    std::vector<uint64_t> fingerprint;
  };

  /// External SVG documents admitted in the current admission pass, keyed by URL.
  VectorMap<RcString, AdmittedDocument> admittedExternalSvgs_;

  /// Documents of \ref loadPaintServerDocument, keyed by URL.
  VectorMap<RcString, AdmittedDocument> admittedPaintServerDocuments_;

  /// The document of \p url in \p admitted, or `std::nullopt` if it must be admitted again.
  std::optional<SVGDocumentHandle> reuseAdmission(
      const VectorMap<RcString, AdmittedDocument>& admitted, std::string_view url) const;

  /// Record in \p admitted that \p document was admitted for \p url, or refused if it is empty.
  void recordAdmission(VectorMap<RcString, AdmittedDocument>& admitted, std::string_view url,
                       const std::optional<SVGDocumentHandle>& document) const;

  /// The document cache, bound to the resource family once after \ref beginPaintServerPass. Later
  /// documents of the pass are charged to that binding when they are admitted.
  SubDocumentCache& preparePaintServerCache();

  /// Whether \ref preparePaintServerCache has bound the cache in this pass.
  bool paintServerCachePrepared_ = false;

  /// Whether \ref warnAboutPaintServerLimit has warned.
  bool paintServerLimitReported_ = false;

  /// The \ref cacheGeneration for which \ref mayUsePaintServerUrl has warned.
  uint64_t blockedPaintServersReported_ = 0;

  /// Whether paint referred to another file in this pass.
  bool paintServerFilesUsed_ = false;

  /// Whether \ref fetchSvgFile is running. Its loader can draw this document.
  bool isFetchingSvgFile_ = false;

  /// See \ref hasMissedPaintServers. The authored references by the URL of their document.
  VectorMap<RcString, RcString> missedPaintServers_;

  /// The generation in which a missed paint server was loaded last, see \ref contentGeneration.
  uint64_t paintServerGeneration_ = 0;

  /// External fetch resource-limit accounting.
  mutable FetchSecurityStats fetchSecurityStats_;
};

}  // namespace donner::svg::components
