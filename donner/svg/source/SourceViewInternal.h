#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/FileOffset.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/TreeObserver.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/source/ChildLengths.h"
#include "donner/svg/source/NodeLengths.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/WorkingText.h"

namespace donner::svg::source {

/// Located attribute span inside an opening tag.
struct LocatedAttribute {
  /// Full attribute range including name, `=`, and quoted value (document bytes).
  SourceRange fullRange;
  /// Unquoted value range (document bytes).
  SourceRange valueRange;
  /// Quote character (`"` or `'`).
  char quote = '"';
  /// Leading whitespace byte offset before the attribute name (document bytes).
  std::size_t leadingWhitespaceStart = 0;
};

/// Locate attribute \p name inside an opening tag occupying `[tagStart, tagEnd)` in \p source. If
/// the tag has it more than once, this is the last one, whose value the parser takes.
[[nodiscard]] std::optional<LocatedAttribute> FindAttributeInOpeningTag(
    std::string_view source, std::size_t tagStart, std::size_t tagEnd,
    const xml::XMLQualifiedNameRef& name);

/// The change that removes attribute \p name from an opening tag at `[tagStart, tagEnd)` in
/// \p source, everywhere it occurs. `std::nullopt` if the tag does not have it.
[[nodiscard]] std::optional<SourceByteDelta> PlanAttributeRemoval(
    std::string_view source, std::size_t tagStart, std::size_t tagEnd,
    const xml::XMLQualifiedNameRef& name);

/// Return the insertion offset right before the closing `>` or `/>` of an opening tag.
[[nodiscard]] std::optional<std::size_t> FindOpeningTagInsertOffset(std::string_view source,
                                                                    std::size_t tagStart,
                                                                    std::size_t tagEnd);

/// Append everything in \p text that looks like a reference to an entity of the document, also in
/// comments and other text where it is none.
void AppendCustomReferences(std::string_view text, std::vector<std::string_view>& out);

/// The references to entities of the document in the text and the attributes of \p fragment.
[[nodiscard]] std::vector<std::string_view> CustomReferencesInMarkup(std::string_view fragment);

/// Return true if \p fragment contains any non-character XML entity reference token.
[[nodiscard]] bool ContainsEntityReference(std::string_view fragment);

/// Return true if \p source contains a `<!DOCTYPE` declaration parsed by XMLParser.
[[nodiscard]] bool ContainsDoctype(std::string_view source);

/// Take over what the parser found out about the document type declaration.
void CopyDoctypeContext(const Registry& from, Registry& to);

/// Concatenate all `<!DOCTYPE ...>` declaration slices reported by XMLParser on \p reg.
[[nodiscard]] std::string ExtractParsedDoctypeDeclarations(const Registry& reg,
                                                           std::string_view source);

/// Extract all `<!DOCTYPE ...>` declaration bytes found by XMLParser in \p prolog.
[[nodiscard]] std::string ExtractDoctypeDeclaration(std::string_view prolog);

/// Conservative check for whether an unparsed snippet might introduce a DOCTYPE declaration.
[[nodiscard]] bool MightMentionDoctype(std::string_view fragment);

/// Whether the parser found the start of \p node in the value of an entity. Then the node has no
/// position of its own in the source.
[[nodiscard]] bool StartsInsideEntity(const xml::XMLNode& node);

/// Initialize \ref SourceNodeLengths on \p rootEntity and its descendants from \p source.
[[nodiscard]] bool AssignSubtreeLengthsFromSource(Registry& registry, Entity rootEntity,
                                                  std::string_view source,
                                                  bool* outHasEntityExpanded = nullptr,
                                                  bool allowEntityExpanded = false);

/// Return true if any attached node in \p registry carries `fromEntityExpansion`.
[[nodiscard]] bool RegistryHasEntityExpandedNodes(const Registry& registry, Entity rootEntity);

/// Message for a change that \ref WriteAccessUnlessReading refuses.
inline constexpr std::string_view kLockedForReading =
    "Document is currently locked for shared reading";

/// The error of a text at \p range that is larger than the limit.
[[nodiscard]] ParseDiagnostic SourceSizeError(SourceRange range);

/// Get write access to a document. Returns `std::nullopt` if this thread reads the document and
/// another one does too, because then this thread would wait for itself.
[[nodiscard]] std::optional<DocumentWriteAccess> WriteAccessUnlessReading(DocumentState& state);

struct SourceViewImpl;

/// Options to parse a whole file for a view with \p options.
///
/// @param encoding Encoding of the file.
[[nodiscard]] xml::XMLParser::Options BuildSourceXmlOptions(const SourceView::Options& options,
                                                            xml::XMLSourceEncoding encoding);

/// Options to parse a part of the text of \p impl, or a changed text, as it was parsed at first.
/// The size is not limited, because the text of an edit is checked on its own.
[[nodiscard]] xml::XMLParser::Options BuildFragmentXmlOptions(const SourceViewImpl& impl);

/// Whether the document type declaration is behind the start of the root element. The parser
/// accepts it there with a warning, and only the text behind it can use its entities.
[[nodiscard]] bool HasMisplacedDoctype(const SourceViewImpl& impl);

/// Internal state of \ref SourceView. The view owns it, and so does a change of the document that
/// runs on another thread while the view is destroyed.
struct SourceViewImpl : std::enable_shared_from_this<SourceViewImpl> {
  struct PendingChildShift {
    std::size_t origOffset = 0;
    std::ptrdiff_t delta = 0;
    bool isInsertion = false;
  };

  /// The opening tags at the start of the text of a pane with drafts.
  struct PaneTags {
    std::size_t bytesRead = 0;        ///< Size of the part of the pane that was read.
    std::vector<std::size_t> starts;  ///< Offsets in the pane, in order.
  };

  struct PendingCommit {
    /// The text after the changes, if there is more than one.
    WorkingText nextSourceText;
    SourceDraftList workingDrafts;
    std::vector<SourceByteDelta> byteDeltas;
    /// The source of each removed node, or nothing for a node whose stored source gets invalid.
    std::unordered_map<Entity, std::optional<RemovedNodeSourceCache>> removalCaches;
    std::vector<Entity> droppedRemovalCaches;
    std::unordered_map<Entity, SourceNodeLengths> workingLengths;
    std::unordered_map<Entity, Entity> workingParents;
    /// The children of the elements whose children change.
    std::unordered_map<Entity, ChildLengths> workingChildren;
    std::unordered_map<Entity, std::vector<PendingChildShift>> parentChildShifts;
    std::unordered_map<Entity, std::pair<std::size_t, std::size_t>> dirtyParentBlocks;
    std::unordered_set<Entity> removedChildren;
    std::vector<Entity> erasedLengths;
    std::unordered_map<Entity, std::optional<std::string>> initSubtreeBytes;
    std::size_t projectedSourceSize = 0;
    std::uint64_t siblingsVisited = 0;
    std::uint64_t textBytesVisited = 0;
    PaneTags paneTags;
    std::ptrdiff_t prologBytesDelta = 0;
    std::ptrdiff_t epilogBytesDelta = 0;
    bool trackWorkingChildren = false;
    bool useInPlaceDeltas = false;
    bool useFastChildShifts = false;
    bool removedDoctype = false;
  };

  class Observer final : public donner::components::TreeObserver {
  public:
    explicit Observer(SourceViewImpl& owner) : owner_(owner) {}

    Expected<void, DomError> check(std::vector<donner::components::TreeChange>& group) override;
    void commit() override;
    [[nodiscard]] bool usesRemovedNodes() const override { return owner_.suppressObserver; }

    [[nodiscard]] std::string_view sourceText() const override { return owner_.sourceText; }
    [[nodiscard]] std::uint64_t sourceVersion() const override { return owner_.sourceVersion; }
    [[nodiscard]] std::size_t maximumSourceSize() const override {
      return owner_.options.maximumSourceSize;
    }
    [[nodiscard]] bool hasCleanSourceProjection() const override { return owner_.drafts.empty(); }
    [[nodiscard]] std::optional<SourceRange> nodeRange(EntityHandle node) const override;
    [[nodiscard]] std::optional<SourceRange> openingTagRange(EntityHandle node) const override;
    [[nodiscard]] std::optional<SourceRange> closingTagRange(EntityHandle node) const override;
    [[nodiscard]] std::optional<SourceRange> valueRange(EntityHandle node) const override;
    [[nodiscard]] std::optional<SourceRange> attributeRange(
        EntityHandle node, const xml::XMLQualifiedNameRef& name) const override;
    [[nodiscard]] std::optional<SourceRange> attributeValueRange(
        EntityHandle node, const xml::XMLQualifiedNameRef& name) const override;

  private:
    SourceViewImpl& owner_;
  };

  SourceViewImpl(SVGDocument doc, std::string text, std::size_t prolog, std::size_t epilog,
                 const SourceView::Options& opts);

  Registry& registry();
  const Registry& registry() const;
  Entity rootEntity() const;

  /// Let the document tell this object about its changes. A `std::shared_ptr` must own the object.
  /// Nothing has to be undone at the end: the document has a weak pointer, and a change that
  /// already runs on another thread keeps the object alive.
  void attachObserver();
  /// @param allowEntityExpanded Whether nodes can come from references in \ref sourceText.
  bool initializeLengthsFromSource(bool allowEntityExpanded = true);
  /// Whether the text of the pane is larger than the limit. Then no draft is tried.
  [[nodiscard]] bool isPaneTooLarge() const;
  /// Whether a change to \p newSourceSize bytes of accepted text with \p newDrafts makes a text too
  /// large: the accepted one, which can be larger than that of the pane because of a draft that
  /// removes text, or that of the pane. If the pane is too large already, it must not grow.
  [[nodiscard]] bool exceedsSizeLimit(std::size_t newSourceSize,
                                      const SourceDraftList& newDrafts) const;
  /// Read \ref doctypeDeclaration from \ref sourceText again.
  void updateDoctypeDeclaration();
  /// Whether there are lengths, and the root element, the text in front of it and the text behind
  /// it fit into \ref sourceText. Then the range of every node is inside of the text.
  [[nodiscard]] bool hasLengthsInsideSource() const;

  Expected<void, DomError> checkChanges(std::vector<donner::components::TreeChange>& group);
  void commitChanges();
  /// Try to accept drafts, and return how many were accepted.
  ///
  /// Drafts without an error of their own and those over a limit come first.
  ///
  /// @param readWholeText Whether to read the whole pane text once if drafts are left at the end.
  /// @param docScope Range of the accepted text that a draft has to touch to be tried on its own.
  std::size_t retryDraftsImpl(
      bool readWholeText,
      std::optional<std::pair<std::size_t, std::size_t>> docScope = std::nullopt);
  std::optional<ParseDiagnostic> projectElementSubtree(
      const xml::XMLNode& node, bool contentsReparsed,
      std::span<const xml::XMLSourceDelta> deltas = {});
  void appendPendingByteDelta(SourceByteDelta delta, std::size_t coalesceFrom = 0);

  [[nodiscard]] std::optional<SourceRange> nodeRange(Entity entity) const;
  [[nodiscard]] std::optional<SourceRange> openingTagRange(Entity entity) const;
  [[nodiscard]] std::optional<SourceRange> closingTagRange(Entity entity) const;
  [[nodiscard]] std::optional<SourceRange> valueRange(Entity entity) const;
  [[nodiscard]] std::optional<SourceRange> attributeRange(
      Entity entity, const xml::XMLQualifiedNameRef& name) const;
  [[nodiscard]] std::optional<SourceRange> attributeValueRange(
      Entity entity, const xml::XMLQualifiedNameRef& name) const;

  /// The document of the view. It never changes.
  SVGDocument document;
  /// The handle that \ref SourceView::document gives out. A caller can assign to it.
  SVGDocument publicDocument;
  std::string sourceText;
  std::size_t prologBytes = 0;
  std::size_t epilogBytes = 0;
  SourceView::Options options;
  /// Encoding of the file that `sourceText` was decoded from.
  xml::XMLSourceEncoding sourceEncoding = xml::XMLSourceEncoding::Utf8;
  std::uint64_t sourceVersion = 0;
  std::uint64_t domMutationCount = 0;
  std::uint64_t bytesRead = 0;
  std::uint64_t siblingsVisited = 0;
  std::uint64_t textBytesVisited = 0;
  std::uint64_t nodesCompared = 0;
  std::string doctypeDeclaration;
  bool hasDoctypeOrEntities = false;
  bool hasEntityExpandedElements = false;
  bool suppressObserver = false;
  bool retryingDrafts = false;
  bool hasDeferredDraftRetry = false;
  bool lengthsValid = false;
  SourceDraftList drafts;
  std::vector<SourceByteDelta> pendingByteDeltas;
  std::size_t pendingByteDeltasBytes = 0;
  bool pendingByteDeltasOverflowed = false;
  std::optional<PendingCommit> pendingCommit;
  std::optional<std::pair<std::size_t, std::size_t>> lastAcceptedRetryScope;
  std::vector<std::pair<std::size_t, std::size_t>> activeFoldedDrafts;
  Observer observer;
};

/// Make \p root and all elements in it XML nodes, unless they are already.
void EnsureXmlElementSubtree(xml::XMLDocument& xmlDoc, Registry& reg, Entity root);

/// Add the namespaces to the root element \p root and the elements in it that \ref WriteSvg
/// declares in the text and that the document does not have. A document made by code has none, and
/// the root element can also have lost its declaration.
[[nodiscard]] Expected<void, DomError> DeclareWrittenNamespaces(Registry& registry, Entity root);

}  // namespace donner::svg::source
