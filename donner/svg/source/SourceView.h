#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceDraft.h"

namespace donner::xml {
class XMLNode;
}

namespace donner::svg {
class SVGElement;
class SVGStyleElement;
}  // namespace donner::svg

namespace donner::svg::source {

/// One source-pane text edit expressed in pane-space byte coordinates.
struct SourceEdit {
  /// Inclusive start offset in pane text bytes.
  std::size_t start = 0;
  /// Exclusive end offset in pane text bytes.
  std::size_t end = 0;
  /// Replacement text bytes.
  std::string replacement;
  /// Optional expected source version (`std::nullopt` skips the optimistic check).
  std::optional<std::uint64_t> expectedVersion;
  /// When true, record a rejected edit as a draft without retrying the drafts now and without
  /// reading the whole text. An editor sets it while the user types, and calls
  /// \ref SourceView::retryDrafts when the user pauses.
  bool deferDraftRetry = false;
};

/// Typed reason why a \ref SourceEdit was refused or stayed a draft.
enum class SourceEditFailureReason : std::uint8_t {
  None,
  LockedByCurrentThreadReader,  ///< This thread reads the document, and so does another one.
  StaleVersion,
  InvalidRange,
  OverlapsDraft,
  IncrementalBudgetExhausted,
  NeedsWholeText,   ///< Only a read of the whole text can tell. \ref SourceView::retryDrafts does
                    ///< it.
  SourceSizeLimit,  ///< The text of the pane is too large. If the result is not over a limit, the
                    ///< accepted text only has no room for the edit without the other drafts.
  TreeNodeLimit,
  TreeDepthLimit,
  EntitySubstitutionLimit,
  ParsedPayloadLimit,
  ParseError,
};

/// Stream formatter for \ref SourceEditFailureReason.
std::ostream& operator<<(std::ostream& os, SourceEditFailureReason reason);

/// Result of applying a \ref SourceEdit through \ref SourceView.
struct SourceEditResult {
  /// True when the edit was accepted into the live document tree.
  bool accepted = false;
  /// True when the edit was stored as a draft rather than applied to the tree.
  bool keptAsDraft = false;
  /// True when the edit exceeded a resource limit (blocks saving until fixed).
  bool limitExceeded = false;
  /// True when a stale version or invalid range caused the edit to be ignored.
  bool refused = false;
  /// Typed classification of refusal or draft failure.
  SourceEditFailureReason failureReason = SourceEditFailureReason::None;
  /// Diagnostic explaining refusal or why the edit stayed a draft.
  std::optional<ParseDiagnostic> diagnostic;
  /// Resulting source version.
  std::uint64_t sourceVersion = 0;
};

/// One accepted byte replacement delta in document-space coordinates.
struct SourceByteDelta {
  /// Inclusive start offset in document bytes before the replacement.
  std::size_t start = 0;
  /// Inclusive start offset in pane bytes before the replacement.
  std::size_t paneStart = 0;
  /// Number of bytes replaced starting at \ref start.
  std::size_t oldLength = 0;
  /// New bytes inserted at \ref start.
  std::string newText;
  /// Bytes removed starting at \ref start.
  std::string oldText;
  /// False if the document accepted text that the pane had already, so that only the document
  /// changed.
  bool changesPane = true;
};

/// Internal implementation state of \ref SourceView.
struct SourceViewImpl;

/**
 * Owns the live source-text projection attached to an \ref SVGDocument.
 *
 * The document text always matches the live tree. Canvas mutations route through an internal
 * observer to update only the touched byte spans and ancestor lengths; unaccepted source-pane
 * edits stay in \ref SourceDraftList until repaired.
 *
 * Moving a \ref SourceView preserves its observer registration and every live DOM handle.
 *
 * **Threads.** \ref Open, \ref Attach, \ref applyEdit, \ref applyAcceptedDocumentEdit,
 * \ref retryDrafts and \ref replaceElements get write access to the document themselves. The view
 * can also be destroyed while another thread uses the document. All other functions, such as
 * \ref sourceText, \ref drafts and \ref nodeRange, take no access. If another thread can change the
 * document meanwhile, the caller must hold read or write access as long as it uses the result.
 * Access to the document does not protect the view itself: only one thread at a time may call its
 * functions that are not `const`, move it or destroy it.
 */
class SourceView {
public:
  /// Construction and resource options for a \ref SourceView.
  struct Options {
    /// Default options.
    constexpr Options() {}

    /// Parser options used for initial load and incremental reparses.
    parser::SVGParser::Options parseOptions;
    /// Whether to preserve XML comments in the tree and source text.
    bool preserveComments = true;
    /// Whether to preserve processing instructions in the tree and source text.
    bool preserveProcessingInstructions = true;
    /// Maximum accepted source text size in bytes.
    std::size_t maximumSourceSize = parser::SVGParser::kDefaultMaximumInputSize;
    /// Whether references to declared entities stand for their values, see
    /// \ref xml::XMLParser::Options::parseCustomEntities.
    bool parseCustomEntities = true;
    /// Whether all references stay in the values as they are written, also those like `&amp;`, see
    /// \ref xml::XMLParser::Options::disableEntityTranslation. Then a change of the document is
    /// refused if its text needs a reference.
    bool disableEntityTranslation = false;
    /// Maximum depth of entities in entities, see \ref xml::XMLParser::Options::maxEntityDepth.
    int maxEntityDepth = 64;
    /// Maximum custom entity substitutions allowed per parse.
    std::uint64_t maxEntitySubstitutions = 1'000;
    /// Maximum attributes of an element, see \ref xml::XMLParser::Options::maxAttributesPerElement.
    /// Like the limits of the tree in \ref parseOptions, this and \ref maxTotalAttributes hold for
    /// changes of the document too, except in a view from \ref Attach. There the document keeps its
    /// own limits.
    std::uint64_t maxAttributesPerElement = 1'000;
    /// Maximum attributes of all elements together.
    std::uint64_t maxTotalAttributes = xml::XMLParser::Options::kDefaultMaximumTotalAttributes;
  };

  /**
   * End the view. The document stays as it is, and changes of it have no text any more.
   *
   * This neither waits for nor needs access to the document, so another thread can draw or change
   * the document meanwhile.
   */
  ~SourceView();

  SourceView(const SourceView&) = delete;
  SourceView& operator=(const SourceView&) = delete;
  /// Move-construct preserving the live observer registration.
  SourceView(SourceView&& other) noexcept;
  /// Move-assign preserving the live observer registration.
  SourceView& operator=(SourceView&& other) noexcept;

  /**
   * Parse \p text into an \ref SVGDocument and attach a \ref SourceView preserving exact bytes,
   * prolog/epilog pieces, comments, processing instructions, and doctype.
   */
  static ParseResult<SourceView> Open(std::string_view text, ParseWarningSink& warningSink,
                                      const Options& options = {},
                                      SVGDocument::Settings settings = {});

  /**
   * Serialize an existing embedded \ref SVGDocument with \ref WriteSvg and attach a
   * \ref SourceView while keeping every existing live element handle intact. A document made by
   * code gets the `xmlns` attributes that its text has. They count toward the limits for
   * attributes, see \ref parser::SVGParser::Options.
   *
   * @return The view, or an error if the document already has one, its text is too large, an added
   *   `xmlns` attribute exceeds the limits for attributes, the document was opened with a document
   *   type declaration and its text cannot be opened with \p options, or this thread and another
   *   one read the document.
   */
  static Expected<SourceView, DomError> Attach(SVGDocument document, const Options& options = {});

  /// Access the owned SVG document. The view keeps its document if another one is assigned to the
  /// result.
  [[nodiscard]] SVGDocument& document();
  /// Access the owned SVG document.
  [[nodiscard]] const SVGDocument& document() const;

  /// Accepted document text that matches the live tree byte-for-byte.
  [[nodiscard]] std::string_view sourceText() const;

  /// Source-pane text with every pending draft substituted into \ref sourceText.
  [[nodiscard]] std::string paneText() const;

  /// Byte length of \ref paneText computed without allocating the pane string.
  [[nodiscard]] std::size_t paneSize() const;

  /// Monotonic version raised on every accepted canvas or source edit.
  [[nodiscard]] std::uint64_t sourceVersion() const;

  /// Encoding of the file that \ref Open read, or UTF-8 after \ref Attach. It never changes, so it
  /// can be read without access to the document.
  [[nodiscard]] xml::XMLSourceEncoding sourceEncoding() const;

  /// Configured maximum source size in bytes.
  [[nodiscard]] std::size_t maximumSourceSize() const;

  /// True when no unaccepted drafts are pending.
  [[nodiscard]] bool hasCleanSourceProjection() const;

  /// True when at least one draft is pending.
  [[nodiscard]] bool hasDrafts() const;

  /// True when the text of the pane is too large or a draft exceeded another resource limit
  /// (blocks saving).
  [[nodiscard]] bool hasLimitError() const;

  /// Current pending drafts in document order.
  [[nodiscard]] const SourceDraftList& drafts() const;

  /// Most recent draft diagnostic, if any draft is pending.
  [[nodiscard]] std::optional<ParseDiagnostic> latestDiagnostic() const;

  /// Byte lengths before and after the root element (prolog and epilog).
  [[nodiscard]] std::size_t prologBytes() const;
  /// Byte length after the root element (epilog).
  [[nodiscard]] std::size_t epilogBytes() const;

  /// Apply a source-pane edit using the bounded run algorithm and draft tracking.
  SourceEditResult applyEdit(const SourceEdit& edit);

  /// Apply a byte replacement directly to \ref sourceText in accepted document coordinates,
  /// preserving and shifting any pending drafts without folding or retrying them. The edit is
  /// refused with \ref SourceEditFailureReason::OverlapsDraft if a draft replaces a part of the
  /// range, or is an insertion at the same place.
  SourceEditResult applyAcceptedDocumentEdit(std::size_t docStart, std::size_t docEnd,
                                             std::string_view replacement);

  /// Whether there are drafts that \ref retryDrafts has to read: those that an edit with
  /// \ref SourceEdit::deferDraftRetry left, and those that can be valid since another change. False
  /// while the text of the pane is too large, because then no draft can be read.
  [[nodiscard]] bool hasDeferredDraftRetry() const;

  /// Retry pending drafts until none is accepted; returns the count accepted.
  std::size_t retryDrafts();

  /// Discard the drafts that exceeded a resource limit. If the text of the pane is still too large,
  /// discard those that add the most text until it fits, and first those that wait for room.
  void clearLimitDrafts();

  /// Map an accepted document byte offset to the corresponding pane-text byte offset.
  [[nodiscard]] std::size_t documentToPaneOffset(std::size_t docOffset) const;

  /// Map a pane-text byte offset to the corresponding accepted document byte offset.
  [[nodiscard]] std::size_t paneToDocumentOffset(std::size_t paneOffset) const;

  /// Locate the SVG element whose opening tag begins at \p docOffset in accepted document bytes.
  [[nodiscard]] std::optional<SVGElement> elementAtOpeningOffset(std::size_t docOffset) const;

  /// Locate the SVG element whose opening tag begins at \p paneOffset in pane text bytes.
  [[nodiscard]] std::optional<SVGElement> elementAtPaneOpeningOffset(std::size_t paneOffset) const;

  /// Compute the document-space byte delta that setting or removing attribute \p name on
  /// \p element would produce, without mutating the tree or source text.
  [[nodiscard]] std::optional<SourceByteDelta> planAttributeChange(
      const SVGElement& element, const xml::XMLQualifiedNameRef& name,
      std::optional<std::string_view> newValue) const;

  /// Compute the byte delta for setting or removing attribute \p name inside \p openingTagBytes
  /// starting at \p baseOffset, without touching the document or ECS registry.
  [[nodiscard]] static std::optional<SourceByteDelta> PlanOpeningTagAttributeChange(
      std::string_view openingTagBytes, std::size_t baseOffset,
      const xml::XMLQualifiedNameRef& name, std::optional<std::string_view> newValue);

  /// One element replacement inside an atomic \ref replaceElements batch.
  struct ElementReplacement {
    /// Parent element containing \ref original.
    SVGElement parent;
    /// Existing child element to remove.
    SVGElement original;
    /// New element inserted before \ref original. It has no parent, and it does not contain the
    /// \ref parent of any replacement.
    SVGElement replacement;
  };

  /// Atomically insert every replacement before its original and remove all originals in one
  /// validated transaction. Refused if this thread and another one read the document, or if a
  /// replacement is not new.
  Expected<void, DomError> replaceElements(std::span<const ElementReplacement> replacements);

  /// Byte range of \p node in the accepted document text.
  [[nodiscard]] std::optional<SourceRange> nodeRange(const xml::XMLNode& node) const;
  /// Byte range of \p element in the accepted document text.
  [[nodiscard]] std::optional<SourceRange> nodeRange(const SVGElement& element) const;
  /// Opening-tag byte range of \p node.
  [[nodiscard]] std::optional<SourceRange> openingTagRange(const xml::XMLNode& node) const;
  /// Opening-tag byte range of \p element.
  [[nodiscard]] std::optional<SourceRange> openingTagRange(const SVGElement& element) const;
  /// Closing-tag byte range of \p node, if not self-closing.
  [[nodiscard]] std::optional<SourceRange> closingTagRange(const xml::XMLNode& node) const;
  /// Closing-tag byte range of \p element, if not self-closing.
  [[nodiscard]] std::optional<SourceRange> closingTagRange(const SVGElement& element) const;
  /// Inner content/value byte range of \p node.
  [[nodiscard]] std::optional<SourceRange> valueRange(const xml::XMLNode& node) const;
  /// Inner content/value byte range of \p element.
  [[nodiscard]] std::optional<SourceRange> valueRange(const SVGElement& element) const;
  /// Full byte range of attribute \p name on \p element.
  [[nodiscard]] std::optional<SourceRange> attributeRange(
      const SVGElement& element, const xml::XMLQualifiedNameRef& name) const;
  /// Unquoted value byte range of attribute \p name on \p element.
  [[nodiscard]] std::optional<SourceRange> attributeValueRange(
      const SVGElement& element, const xml::XMLQualifiedNameRef& name) const;

  /// Map a local CSS byte range inside a `<style>` element's text to document bytes.
  [[nodiscard]] std::optional<SourceRange> mapStylesheetRange(const SVGStyleElement& styleElement,
                                                              const SourceRange& cssRange) const;

  /// Drain accepted byte deltas produced since the previous call (used by undo/sync).
  /// When \p overflowed is non-null, it is set to true if deltas were dropped past the queue cap.
  std::vector<SourceByteDelta> takePendingByteDeltas(bool* overflowed = nullptr);

  /// Testing/benchmark helper: cumulative bytes inspected by source-to-canvas parses.
  [[nodiscard]] std::uint64_t bytesReadForTesting() const;
  /// Testing helper: reset the bytes-read counter.
  void resetBytesReadForTesting();
  /// Testing helper: how often tree changes looked at a sibling one by one to find a place in the
  /// source.
  [[nodiscard]] std::uint64_t siblingsVisitedForTesting() const;
  /// Testing helper: how many bytes of the text tree changes moved, or read to find a place in a
  /// pane with drafts.
  [[nodiscard]] std::uint64_t textBytesVisitedForTesting() const;
  /// Testing helper: how often source edits looked at a node or at a part that stays, to find what
  /// belongs together before and after the edit.
  [[nodiscard]] std::uint64_t nodesComparedForTesting() const;
  /// Testing helper: verify every attached node's length matches tags + children sum.
  [[nodiscard]] bool verifyLengthSumsForTesting() const;

private:
  explicit SourceView(std::shared_ptr<SourceViewImpl> impl);

  /// A change on another thread can own this too, until it is finished.
  std::shared_ptr<SourceViewImpl> impl_;
};

}  // namespace donner::svg::source
