#include <algorithm>
#include <cassert>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/TreeObserver.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/SourceViewInternal.h"

namespace donner::svg::source {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeChange;
using donner::components::TreeChangeError;
using donner::components::TreeChangeKind;
using donner::components::TreeComponent;

constexpr std::string_view kRunTag = "__donner_run__";
constexpr std::string_view kKeepTag = "__donner_keep__";

void CollectUsedTagSuffixes(std::string_view haystack, std::string_view base, bool& baseUsed,
                            std::unordered_set<std::size_t>& usedSuffixes) {
  std::size_t pos = 0;
  while ((pos = haystack.find(base, pos)) != std::string_view::npos) {
    const std::size_t after = pos + base.size();
    if (after < haystack.size() && haystack[after] == '_') {
      std::size_t numStart = after + 1;
      std::size_t numEnd = numStart;
      while (numEnd < haystack.size() && haystack[numEnd] >= '0' && haystack[numEnd] <= '9') {
        ++numEnd;
      }
      if (numEnd > numStart) {
        std::size_t suffix = 0;
        const auto [ptr, ec] =
            std::from_chars(haystack.data() + numStart, haystack.data() + numEnd, suffix);
        if (ec == std::errc{} && ptr == haystack.data() + numEnd) {
          usedSuffixes.insert(suffix);
        }
      }
    } else {
      baseUsed = true;
    }
    pos = after;
  }
}

std::string ChooseAbsentTag(std::string_view base, std::string_view haystackA,
                            std::string_view haystackB = {}) {
  bool baseUsed = false;
  std::unordered_set<std::size_t> usedSuffixes;
  CollectUsedTagSuffixes(haystackA, base, baseUsed, usedSuffixes);
  CollectUsedTagSuffixes(haystackB, base, baseUsed, usedSuffixes);
  if (!baseUsed) {
    return std::string(base);
  }
  for (std::size_t suffix = 0;; ++suffix) {
    if (!usedSuffixes.contains(suffix)) {
      return std::string(base) + "_" + std::to_string(suffix);
    }
  }
}

struct SuppressObserverGuard {
  SourceViewImpl& impl;
  bool previous;
  explicit SuppressObserverGuard(SourceViewImpl& i) : impl(i), previous(i.suppressObserver) {
    impl.suppressObserver = true;
  }
  ~SuppressObserverGuard() { impl.suppressObserver = previous; }
};

bool IsDataNode(const Registry& registry, Entity entity) {
  const auto node = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), entity));
  return node.has_value() && node->type() == xml::XMLNode::Type::Data;
}

bool IsNamespaceAttr(const xml::XMLQualifiedNameRef& attr) {
  return (attr.namespacePrefix.empty() && attr.name == "xmlns") ||
         attr.namespacePrefix == "xmlns" ||
         (attr.namespacePrefix.empty() && std::string_view(attr.name).starts_with("xmlns:"));
}

/// The reason of an edit that fails with an error of \p kind.
SourceEditFailureReason FailureReasonOf(DiagnosticKind kind) {
  switch (kind) {
    case DiagnosticKind::SourceSizeLimit: return SourceEditFailureReason::SourceSizeLimit;
    case DiagnosticKind::EntityLimit: return SourceEditFailureReason::EntitySubstitutionLimit;
    case DiagnosticKind::NodeLimit: return SourceEditFailureReason::TreeNodeLimit;
    case DiagnosticKind::DepthLimit: return SourceEditFailureReason::TreeDepthLimit;
    case DiagnosticKind::AttributeLimit: return SourceEditFailureReason::ParsedPayloadLimit;
    case DiagnosticKind::General:
    case DiagnosticKind::UnclosedSection:
    case DiagnosticKind::UnclosedElement: return SourceEditFailureReason::ParseError;
  }
  return SourceEditFailureReason::ParseError;
}

void RecordDiagnosticFailure(const ParseDiagnostic& diagnostic, SourceEditResult& outResult) {
  outResult.diagnostic = diagnostic;
  outResult.failureReason = FailureReasonOf(diagnostic.kind);
  outResult.limitExceeded = outResult.limitExceeded || IsLimit(diagnostic.kind);
}

/// An error about an edit as a whole. It has no place until \ref RecordEditAsDraft or
/// \ref SourceView::applyAcceptedDocumentEdit gives it the place of the edit.
ParseDiagnostic ErrorInEdit(RcString reason, DiagnosticKind kind = DiagnosticKind::General) {
  return ParseDiagnostic::Error(std::move(reason), FileOffset::EndOfString(), kind);
}

/// The message for text that nothing is known to be wrong with.
constexpr std::string_view kWaitsForWholeText = "The edit has to wait until the whole text is read";

/// Record that only a read of the whole text can decide about an edit.
void RequireWholeText(SourceEditResult& outResult) {
  outResult.failureReason = SourceEditFailureReason::NeedsWholeText;
  outResult.diagnostic = ErrorInEdit(RcString(kWaitsForWholeText));
}

/// Record that the text of the pane would be too large with an edit.
void RecordTooLarge(SourceEditResult& outResult) {
  const FileOffset end = FileOffset::EndOfString();
  outResult.failureReason = SourceEditFailureReason::SourceSizeLimit;
  outResult.limitExceeded = true;
  outResult.diagnostic = SourceSizeError(
      outResult.diagnostic.has_value() ? outResult.diagnostic->range : SourceRange{end, end});
}

/// Whether the accepted text is not too large if \p oldSize bytes of it become \p newSize bytes.
bool HasRoomInAcceptedText(const SourceViewImpl& impl, std::size_t oldSize, std::size_t newSize) {
  return newSize <= oldSize ||
         impl.sourceText.size() - oldSize + newSize <= impl.options.maximumSourceSize;
}

/// Record that an edit has to wait for room. This is not an error.
void WaitForRoom(SourceEditResult& outResult) {
  RequireWholeText(outResult);
  outResult.failureReason = SourceEditFailureReason::SourceSizeLimit;
}

/// Check \ref HasRoomInAcceptedText. The pane can have room for the edit at the same time, because
/// of a draft that removes text. Then the edit can only be accepted together with that draft.
bool CheckRoomInAcceptedText(const SourceViewImpl& impl, std::size_t oldSize, std::size_t newSize,
                             SourceEditResult& outResult) {
  const bool hasRoom = HasRoomInAcceptedText(impl, oldSize, newSize);
  if (!hasRoom) {
    WaitForRoom(outResult);
  }
  return hasRoom;
}

/// What is known about a text that was not accepted for \p reason.
SourceDraftState DraftStateAfter(SourceEditFailureReason reason) {
  switch (reason) {
    case SourceEditFailureReason::SourceSizeLimit: return SourceDraftState::WaitsForRoom;
    case SourceEditFailureReason::NeedsWholeText:
    case SourceEditFailureReason::IncrementalBudgetExhausted:
      return SourceDraftState::NeedsWholeText;
    default: return SourceDraftState::HasError;
  }
}

/// Whether \p reason says nothing about the text itself, so that a read of the whole text has to
/// tell what is wrong with it.
bool HasNoVerdictOnText(SourceEditFailureReason reason) {
  return DraftStateAfter(reason) != SourceDraftState::HasError;
}

std::vector<Entity> CollectChildren(const Registry& registry, Entity parent) {
  std::vector<Entity> children;
  for (Entity cur = registry.get<TreeComponent>(parent).firstChild(); cur != entt::null;
       cur = registry.get<TreeComponent>(cur).nextSibling()) {
    if (IsXmlSourceEntity(registry, cur)) {
      children.push_back(cur);
    }
  }
  return children;
}

struct KeptPlaceholder {
  /// Neighbors with the same parent, in document order.
  std::vector<Entity> entities;
  /// Whether \ref entities are the children behind the run instead of nodes in it.
  bool behindRun = false;
  std::size_t docStart = 0;
  std::size_t docEnd = 0;
  std::size_t wrappedStart = 0;
  std::size_t wrappedEnd = 0;
};

struct SiblingRun {
  Entity parent = entt::null;
  std::size_t firstIndex = 0;
  std::size_t lastIndex = 0;  ///< Exclusive.
  std::size_t docStart = 0;
  std::size_t docEnd = 0;
  std::size_t parentOpenEnd = 0;
  std::vector<Entity> children;
  std::vector<std::size_t> childStarts;
  std::vector<std::size_t> childEnds;
  std::vector<KeptPlaceholder> kept;
  /// For each placeholder, and for the end, how many bytes the parts of the document in front of it
  /// have more than their placeholders.
  std::vector<std::ptrdiff_t> keptDeltas{0};
  std::string runTag{kRunTag};
  std::string keepTag{kKeepTag};
  std::string wrappedPrefix;
  std::string runText;
  std::string wrappedText;
  /// Whether elements that the edit does not touch are read as placeholders.
  bool keepsElements = true;
  bool wrapsSingleOpeningTag = false;
  /// Whether a tag in \ref runText has no end in front of a placeholder, so that the text of the
  /// placeholder can have it.
  bool tagEndsInPlaceholder = false;
  Entity wrappedElement = entt::null;
};

bool KeepNodeLocationMatches(const xml::XMLNode& node, const KeptPlaceholder& kept) {
  const std::optional<SourceRange> loc = node.getNodeLocation();
  return loc.has_value() && loc->start.offset == kept.wrappedStart &&
         loc->end.offset == kept.wrappedEnd;
}

std::optional<std::size_t> ParseKeepIndex(const xml::XMLNode& node, const SiblingRun& run) {
  if (node.type() != xml::XMLNode::Type::Element || node.tagName().name != run.keepTag) {
    return std::nullopt;
  }
  const std::optional<RcString> value = node.getAttribute("k");
  if (!value.has_value()) {
    return std::nullopt;
  }
  std::size_t index = 0;
  const std::string_view text(*value);
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), index);
  if (ec != std::errc{} || ptr != text.data() + text.size() || index >= run.kept.size()) {
    return std::nullopt;
  }
  return KeepNodeLocationMatches(node, run.kept[index]) ? std::optional<std::size_t>(index)
                                                        : std::nullopt;
}

/// The nodes that \p node keeps, or null if it is no placeholder.
const KeptPlaceholder* FindKept(const xml::XMLNode& node, const SiblingRun& run) {
  const std::optional<std::size_t> index = ParseKeepIndex(node, run);
  return index.has_value() ? &run.kept[*index] : nullptr;
}

/// \p value of an attribute with quotes, so that a view with \p options reads the same value.
/// `std::nullopt` if no text has this value.
std::optional<std::string> QuoteAttributeValue(const SourceView::Options& options,
                                               const std::string& value) {
  if (options.disableEntityTranslation) {
    // INVARIANT: The value is the text between the quotes in the source, so it does not have both
    // kinds of quotes.
    const char quote = value.find('"') == std::string::npos ? '"' : '\'';
    return quote + value + quote;
  }
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(value, '"');
  return escaped.has_value() ? std::make_optional("\"" + escaped->str() + "\"") : std::nullopt;
}

std::string BuildNamespaceWrapperOpen(const SourceViewImpl& impl, Entity parent,
                                      std::string_view runTag) {
  std::string tag = "<";
  tag.append(runTag);
  for (const auto& [prefix, uri] : CollectNamespaceBindings(impl.registry(), parent)) {
    if (const std::optional<std::string> quoted = QuoteAttributeValue(impl.options, uri)) {
      tag.append(prefix.empty() ? " xmlns=" : " xmlns:" + prefix + "=");
      tag.append(*quoted);
    }
  }
  tag.push_back('>');
  return tag;
}

bool RangeOverlaps(std::size_t aStart, std::size_t aEnd, std::size_t bStart, std::size_t bEnd) {
  if (aStart == aEnd && bStart == bEnd) {
    return aStart == bStart;
  }
  if (aStart == aEnd) {
    return aStart >= bStart && aStart <= bEnd;
  }
  if (bStart == bEnd) {
    return bStart >= aStart && bStart <= aEnd;
  }
  return aStart < bEnd && bStart < aEnd;
}

void UpdateRunBounds(SiblingRun& run) {
  std::size_t start = run.parentOpenEnd;
  if (run.firstIndex < run.childStarts.size()) {
    start = run.childStarts[run.firstIndex];
  }
  std::size_t end = start;
  if (run.lastIndex > run.firstIndex && run.lastIndex <= run.childEnds.size()) {
    end = run.childEnds[run.lastIndex - 1];
  }
  run.docStart = start;
  run.docEnd = end;
}

bool ExpandRunForDrafts(const SourceDraftList& drafts, SiblingRun& run) {
  bool expanded = false;
  for (const SourceDraft& draft : drafts.entries()) {
    if (draft.start < run.docStart && draft.end >= run.docStart && run.firstIndex > 0) {
      --run.firstIndex;
      expanded = true;
    }
    if (draft.start <= run.docEnd && draft.end > run.docEnd &&
        run.lastIndex < run.children.size()) {
      ++run.lastIndex;
      expanded = true;
    }
  }
  return expanded;
}

bool IsEntityExpandedNode(const Registry& reg, Entity entity) {
  const auto* lengths = reg.try_get<SourceNodeLengths>(entity);
  return lengths != nullptr && lengths->fromEntityExpansion;
}

/// Whether \p entity can have content from the same reference as \p neighbor, a node that is next
/// to it and comes from an entity.
bool SharesReferenceWith(const Registry& reg, Entity entity, Entity neighbor) {
  return IsEntityExpandedNode(reg, neighbor) &&
         (IsEntityExpandedNode(reg, entity) || IsDataNode(reg, entity));
}

bool ShouldExpandRunLeft(const Registry& reg, const SiblingRun& run) {
  if (run.firstIndex == 0) {
    return false;
  }
  const Entity left = run.children[run.firstIndex - 1];
  if (IsDataNode(reg, left)) {
    return true;
  }
  return run.firstIndex < run.lastIndex &&
         SharesReferenceWith(reg, run.children[run.firstIndex], left);
}

bool ShouldExpandRunRight(const Registry& reg, const SiblingRun& run) {
  if (run.lastIndex >= run.children.size()) {
    return false;
  }
  const Entity right = run.children[run.lastIndex];
  if (IsDataNode(reg, right)) {
    return true;
  }
  return run.firstIndex < run.lastIndex &&
         SharesReferenceWith(reg, run.children[run.lastIndex - 1], right);
}

void ExtendRunOverAdjacentTextAndDrafts(const Registry& reg, const SourceDraftList& drafts,
                                        SiblingRun& run) {
  bool expanded = true;
  while (expanded) {
    expanded = false;
    if (ShouldExpandRunLeft(reg, run)) {
      --run.firstIndex;
      expanded = true;
    }
    if (ShouldExpandRunRight(reg, run)) {
      ++run.lastIndex;
      expanded = true;
    }
    UpdateRunBounds(run);
    expanded = ExpandRunForDrafts(drafts, run) || expanded;
  }
}

std::optional<Entity> FindInteriorInChildren(const Registry& reg, Entity firstChild,
                                             std::uint32_t maxCount, std::size_t& cursor,
                                             std::size_t docStart, std::size_t docEnd,
                                             bool* stopped) {
  std::uint32_t seen = 0;
  for (Entity child = firstChild; child != entt::null && seen < maxCount;
       child = reg.get<TreeComponent>(child).nextSibling()) {
    if (!IsXmlSourceEntity(reg, child)) {
      continue;
    }
    ++seen;
    const auto* lengths = reg.try_get<SourceNodeLengths>(child);
    if (lengths == nullptr) {
      *stopped = true;
      return std::nullopt;
    }
    const std::size_t childStart = cursor;
    const std::size_t childEnd = cursor + lengths->totalBytes;
    cursor = childEnd;
    if (lengths->openingTagBytes > 0 && lengths->closingTagBytes > 0 &&
        docStart >= childStart + lengths->openingTagBytes &&
        docEnd <= childEnd - lengths->closingTagBytes) {
      return child;
    }
  }
  return std::nullopt;
}

std::optional<Entity> FindContainingInteriorChild(const SourceViewImpl& impl, Entity parent,
                                                  std::size_t docStart, std::size_t docEnd) {
  const Registry& reg = impl.registry();
  const auto parentOpen = ComputeOpeningTagRange(reg, impl.rootEntity(), parent, impl.prologBytes);
  if (!parentOpen.has_value() || !parentOpen->end.offset.has_value()) {
    return std::nullopt;
  }
  std::size_t cursor = *parentOpen->end.offset;
  bool stopped = false;
  if (const auto* blockComp = reg.try_get<ChildByteBlocks>(parent);
      blockComp != nullptr && !blockComp->blocks.empty()) {
    for (const ChildByteBlock& block : blockComp->blocks) {
      if (cursor + block.sumBytes <= docStart) {
        cursor += block.sumBytes;
        continue;
      }
      if (cursor > docEnd) {
        return std::nullopt;
      }
      if (const auto found = FindInteriorInChildren(reg, block.head, block.count, cursor, docStart,
                                                    docEnd, &stopped);
          found.has_value() || stopped) {
        return found;
      }
    }
    return std::nullopt;
  }
  return FindInteriorInChildren(reg, reg.get<TreeComponent>(parent).firstChild(),
                                std::numeric_limits<std::uint32_t>::max(), cursor, docStart, docEnd,
                                &stopped);
}

Entity FindDeepestParentForRange(const SourceViewImpl& impl, std::size_t docStart,
                                 std::size_t docEnd) {
  Entity current = impl.rootEntity();
  while (true) {
    const std::optional<Entity> deeper =
        FindContainingInteriorChild(impl, current, docStart, docEnd);
    if (!deeper.has_value()) {
      return current;
    }
    current = *deeper;
  }
}

void AppendRunChild(const Registry& reg, Entity child, std::size_t& cursor, std::size_t docStart,
                    std::size_t docEnd, SiblingRun& run) {
  const auto* lengths = reg.try_get<SourceNodeLengths>(child);
  const std::size_t childStart = cursor;
  const std::size_t childEnd = lengths != nullptr ? cursor + lengths->totalBytes : cursor;
  const std::size_t idx = run.children.size();
  run.children.push_back(child);
  run.childStarts.push_back(childStart);
  run.childEnds.push_back(childEnd);
  cursor = childEnd;
  if (lengths != nullptr && RangeOverlaps(docStart, docEnd, childStart, childEnd)) {
    run.firstIndex = std::min(run.firstIndex, idx);
    run.lastIndex = std::max(run.lastIndex, idx + 1);
  }
}

std::optional<std::pair<std::size_t, std::size_t>> FindOverlappingBlockRange(
    const std::vector<ChildByteBlock>& blocks, std::size_t parentOpenEnd, std::size_t docStart,
    std::size_t docEnd) {
  std::size_t firstBlock = blocks.size();
  std::size_t lastBlock = 0;
  std::size_t bCursor = parentOpenEnd;
  for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
    const std::size_t bEnd = bCursor + blocks[bi].sumBytes;
    const bool touches = RangeOverlaps(docStart, docEnd, bCursor, bEnd) ||
                         (docStart == docEnd && docStart >= bCursor && docStart <= bEnd);
    if (touches) {
      firstBlock = std::min(firstBlock, bi);
      lastBlock = std::max(lastBlock, bi);
    }
    bCursor = bEnd;
  }
  if (firstBlock >= blocks.size()) {
    return std::nullopt;
  }
  return std::make_pair(firstBlock, lastBlock);
}

bool TryPopulateRunFromBlocks(const Registry& reg, const ChildByteBlocks& blockComp,
                              std::size_t docStart, std::size_t docEnd, SiblingRun& run) {
  const auto& blocks = blockComp.blocks;
  const auto overlap = FindOverlappingBlockRange(blocks, run.parentOpenEnd, docStart, docEnd);
  if (!overlap.has_value()) {
    return false;
  }
  const std::size_t winStartBlock = overlap->first > 0 ? overlap->first - 1 : 0;
  const std::size_t winEndBlock = std::min(overlap->second + 1, blocks.size() - 1);
  std::size_t cursor = run.parentOpenEnd;
  for (std::size_t bi = 0; bi < winStartBlock; ++bi) {
    cursor += blocks[bi].sumBytes;
  }
  run.firstIndex = std::numeric_limits<std::size_t>::max();
  run.lastIndex = 0;
  for (std::size_t bi = winStartBlock; bi <= winEndBlock; ++bi) {
    std::uint32_t seen = 0;
    for (Entity child = blocks[bi].head; child != entt::null && seen < blocks[bi].count;
         child = reg.get<TreeComponent>(child).nextSibling()) {
      if (IsXmlSourceEntity(reg, child)) {
        ++seen;
        AppendRunChild(reg, child, cursor, docStart, docEnd, run);
      }
    }
  }
  return true;
}

std::optional<SiblingRun> BuildRunForParent(const SourceViewImpl& impl, Entity parent,
                                            std::size_t docStart, std::size_t docEnd) {
  const Registry& reg = impl.registry();
  const auto parentOpen = ComputeOpeningTagRange(reg, impl.rootEntity(), parent, impl.prologBytes);
  if (!parentOpen.has_value() || !parentOpen->end.offset.has_value()) {
    return std::nullopt;
  }
  SiblingRun run;
  run.parent = parent;
  run.parentOpenEnd = *parentOpen->end.offset;
  const auto* blockComp = reg.try_get<ChildByteBlocks>(parent);
  if (blockComp == nullptr || blockComp->blocks.empty() || !impl.drafts.empty() ||
      impl.hasEntityExpandedElements ||
      !TryPopulateRunFromBlocks(reg, *blockComp, docStart, docEnd, run)) {
    std::vector<Entity> all = CollectChildren(reg, parent);
    run.childStarts.reserve(all.size());
    run.childEnds.reserve(all.size());
    run.firstIndex = all.size();
    run.lastIndex = 0;
    std::size_t cursor = run.parentOpenEnd;
    for (const Entity child : all) {
      AppendRunChild(reg, child, cursor, docStart, docEnd, run);
    }
  }
  if (run.firstIndex > run.lastIndex) {
    run.firstIndex = 0;
    run.lastIndex = run.children.size();
  }
  ExtendRunOverAdjacentTextAndDrafts(reg, impl.drafts, run);
  if (run.children.empty()) {
    run.docEnd = *parentOpen->end.offset + reg.get<SourceNodeLengths>(parent).contentBytes();
  }
  return run;
}

void AppendCleanSegment(std::string& out, std::string_view sourceText, std::size_t& cursor,
                        std::size_t segEnd, bool editInSlice, bool& editApplied,
                        std::size_t editStart, std::size_t editEnd, std::string_view replacement) {
  if (segEnd < cursor) {
    return;
  }
  if (editInSlice && !editApplied && editStart >= cursor && editEnd <= segEnd) {
    out.append(sourceText.substr(cursor, editStart - cursor));
    out.append(replacement);
    cursor = editEnd;
    editApplied = true;
  }
  if (segEnd > cursor) {
    out.append(sourceText.substr(cursor, segEnd - cursor));
    cursor = segEnd;
  }
}

bool DraftTouchesSlice(const SourceDraft& draft, std::size_t sliceStart, std::size_t sliceEnd) {
  return draft.overlapsRange(sliceStart, sliceEnd);
}

bool IsActiveFoldedDraft(const SourceViewImpl& impl, const SourceDraft& draft) {
  return std::ranges::any_of(impl.activeFoldedDrafts, [&](const auto& range) {
    return range.first == draft.start && range.second == draft.end;
  });
}

std::string SpliceSliceWithDraftsAndEdit(const SourceViewImpl& impl, std::size_t sliceStart,
                                         std::size_t sliceEnd, std::size_t editStart,
                                         std::size_t editEnd, std::string_view replacement,
                                         bool& editApplied) {
  std::string out;
  std::size_t cursor = sliceStart;
  const bool editInSlice = !editApplied && editStart >= sliceStart && editEnd <= sliceEnd;
  for (const SourceDraft& draft : impl.drafts.entries()) {
    if (!DraftTouchesSlice(draft, sliceStart, sliceEnd)) {
      continue;
    }
    const bool folded = IsActiveFoldedDraft(impl, draft);
    if (editApplied && folded) {
      continue;
    }
    if (editInSlice && !editApplied && folded) {
      AppendCleanSegment(out, impl.sourceText, cursor, std::min(draft.start, editStart),
                         /*editInSlice=*/false, editApplied, editStart, editEnd, replacement);
      out.append(replacement);
      editApplied = true;
      cursor = std::max(cursor, std::max(draft.end, editEnd));
    } else {
      AppendCleanSegment(out, impl.sourceText, cursor, draft.start, editInSlice, editApplied,
                         editStart, editEnd, replacement);
      out.append(draft.text);
      cursor = std::max(cursor, draft.end);
    }
  }
  AppendCleanSegment(out, impl.sourceText, cursor, sliceEnd, editInSlice, editApplied, editStart,
                     editEnd, replacement);
  return out;
}

bool ChildCanBeKeptAsPlaceholder(const SourceViewImpl& impl, const SiblingRun& run, Entity child,
                                 std::size_t cStart, std::size_t cEnd, std::size_t editStart,
                                 std::size_t editEnd) {
  if (!run.keepsElements || IsEntityExpandedNode(impl.registry(), child)) {
    return false;
  }
  const auto node =
      xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(impl.registry()), child));
  if (!node.has_value() || node->type() != xml::XMLNode::Type::Element) {
    return false;
  }
  return !RangeOverlaps(editStart, editEnd, cStart, cEnd) && !impl.drafts.overlaps(cStart, cEnd);
}

void AppendKeptRangePlaceholder(SiblingRun& run, std::vector<Entity> entities, std::size_t cStart,
                                std::size_t cEnd) {
  if (entities.empty()) {
    return;
  }
  const std::size_t k = run.kept.size();
  const std::size_t wStart = run.wrappedPrefix.size() + run.runText.size();
  run.runText.push_back('<');
  run.runText.append(run.keepTag);
  run.runText.append(" k=\"");
  run.runText.append(std::to_string(k));
  run.runText.append("\"/>");
  const std::size_t wEnd = run.wrappedPrefix.size() + run.runText.size();
  run.kept.push_back(KeptPlaceholder{
      .entities = std::move(entities),
      .docStart = cStart,
      .docEnd = cEnd,
      .wrappedStart = wStart,
      .wrappedEnd = wEnd,
  });
  run.keptDeltas.push_back(run.keptDeltas.back() + static_cast<std::ptrdiff_t>(cEnd - cStart) -
                           static_cast<std::ptrdiff_t>(wEnd - wStart));
}

/// Whether the children of \p parent need exactly the bytes from \p start to \p end. They do not if
/// a stored length is wrong, or if an entity in the content expands to nothing.
bool ChildrenFillRange(const Registry& reg, Entity parent, std::size_t start, std::size_t end) {
  std::size_t remaining = end - start;
  for (const Entity child : CollectChildren(reg, parent)) {
    const auto* lengths = reg.try_get<SourceNodeLengths>(child);
    if (lengths == nullptr || lengths->totalBytes > remaining) {
      return false;
    }
    remaining -= lengths->totalBytes;
  }
  return remaining == 0;
}

/// Whether the children in \p run are behind each other in front of \p contentEnd.
bool ChildrenEndBefore(const SiblingRun& run, std::size_t contentEnd) {
  std::size_t cursor = run.parentOpenEnd;
  for (std::size_t i = 0; i < run.children.size(); ++i) {
    if (run.childStarts[i] < cursor || run.childEnds[i] < run.childStarts[i]) {
      return false;
    }
    cursor = run.childEnds[i];
  }
  return cursor <= contentEnd;
}

void BuildOpeningTagOnlyRun(const SourceViewImpl& impl, SiblingRun& run, Entity child,
                            std::size_t docStart, std::size_t docEnd,
                            std::string_view replacement) {
  const Registry& reg = impl.registry();
  const auto open = ComputeOpeningTagRange(reg, impl.rootEntity(), child, impl.prologBytes);
  const auto close = ComputeClosingTagRange(reg, impl.rootEntity(), child, impl.prologBytes);
  if (!open.has_value() || !close.has_value()) {
    return;
  }
  run.wrapsSingleOpeningTag = true;
  run.wrappedElement = child;
  bool editApplied = false;
  run.runText.append(SpliceSliceWithDraftsAndEdit(impl, *open->start.offset, *open->end.offset,
                                                  docStart, docEnd, replacement, editApplied));
  std::vector<Entity> keptEntities;
  std::size_t firstStart = *open->end.offset;
  std::size_t cursor = *open->end.offset;
  for (Entity grand = reg.get<TreeComponent>(child).firstChild(); grand != entt::null;
       grand = reg.get<TreeComponent>(grand).nextSibling()) {
    if (!IsXmlSourceEntity(reg, grand)) {
      continue;
    }
    const auto* gLengths = reg.try_get<SourceNodeLengths>(grand);
    if (gLengths != nullptr) {
      if (keptEntities.empty()) {
        firstStart = cursor;
      }
      cursor += gLengths->totalBytes;
      keptEntities.push_back(grand);
    }
  }
  AppendKeptRangePlaceholder(run, std::move(keptEntities), firstStart, cursor);
  run.runText.append(
      impl.sourceText.substr(*close->start.offset, *close->end.offset - *close->start.offset));
}

bool HasPrematureUnquotedTagClose(std::string_view tagText) {
  char quote = '\0';
  for (std::size_t i = 0; i + 1 < tagText.size(); ++i) {
    const char c = tagText[i];
    if (quote != '\0') {
      if (c == quote) {
        quote = '\0';
      }
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '>') {
      return true;
    }
  }
  return false;
}

bool DraftCrossesOffset(const SourceDraftList& drafts, std::size_t offset) {
  for (const SourceDraft& draft : drafts.entries()) {
    if (draft.start < offset && draft.end > offset) {
      return true;
    }
  }
  return false;
}

bool TryOpeningTagOnlyOptimization(const SourceViewImpl& impl, SiblingRun& run,
                                   std::size_t docStart, std::size_t docEnd,
                                   std::string_view replacement) {
  if (!run.keepsElements || run.lastIndex != run.firstIndex + 1) {
    return false;
  }
  const Registry& reg = impl.registry();
  const Entity child = run.children[run.firstIndex];
  const auto open = ComputeOpeningTagRange(reg, impl.rootEntity(), child, impl.prologBytes);
  const auto close = ComputeClosingTagRange(reg, impl.rootEntity(), child, impl.prologBytes);
  if (!open.has_value() || !close.has_value() ||
      !ChildrenFillRange(reg, child, *open->end.offset, *close->start.offset) ||
      DraftCrossesOffset(impl.drafts, *open->end.offset)) {
    return false;
  }
  if (docStart < *open->start.offset || docEnd >= *open->end.offset) {
    return false;
  }
  if (impl.drafts.overlaps(*close->start.offset, *close->end.offset)) {
    return false;
  }
  bool probeApplied = false;
  const std::string splicedOpen = SpliceSliceWithDraftsAndEdit(
      impl, *open->start.offset, *open->end.offset, docStart, docEnd, replacement, probeApplied);
  if (HasPrematureUnquotedTagClose(splicedOpen)) {
    return false;
  }
  BuildOpeningTagOnlyRun(impl, run, child, docStart, docEnd, replacement);
  return true;
}

void FlushKeptBatch(SiblingRun& run, std::vector<Entity>& pendingKept, std::size_t& keptStart,
                    std::size_t& keptEnd) {
  if (!pendingKept.empty()) {
    AppendKeptRangePlaceholder(run, std::move(pendingKept), keptStart, keptEnd);
    pendingKept.clear();
  }
}

void AssembleRunText(const SourceViewImpl& impl, SiblingRun& run, std::size_t editStart,
                     std::size_t editEnd, std::string_view replacement) {
  const std::string_view origRunSlice =
      run.docStart <= run.docEnd && run.docEnd <= impl.sourceText.size()
          ? std::string_view(impl.sourceText).substr(run.docStart, run.docEnd - run.docStart)
          : std::string_view();
  run.runTag = ChooseAbsentTag(kRunTag, origRunSlice, replacement);
  run.keepTag = ChooseAbsentTag(kKeepTag, origRunSlice, replacement);
  run.wrappedPrefix =
      impl.doctypeDeclaration + BuildNamespaceWrapperOpen(impl, run.parent, run.runTag);
  run.runText.clear();
  run.kept.clear();
  run.keptDeltas.assign(1, 0);
  run.wrapsSingleOpeningTag = false;
  run.wrappedElement = entt::null;
  if (!TryOpeningTagOnlyOptimization(impl, run, editStart, editEnd, replacement)) {
    if (run.firstIndex == run.lastIndex) {
      bool editApplied = false;
      run.runText = SpliceSliceWithDraftsAndEdit(impl, run.docStart, run.docEnd, editStart, editEnd,
                                                 replacement, editApplied);
    } else {
      std::vector<Entity> pendingKept;
      std::size_t keptStart = 0;
      std::size_t keptEnd = 0;
      bool hasNonKept = false;
      std::size_t nonKeptStart = 0;
      std::size_t nonKeptEnd = 0;
      bool editApplied = false;
      const auto flushNonKept = [&]() {
        if (hasNonKept) {
          run.runText.append(SpliceSliceWithDraftsAndEdit(impl, nonKeptStart, nonKeptEnd, editStart,
                                                          editEnd, replacement, editApplied));
          hasNonKept = false;
        }
      };
      std::size_t cursor = run.docStart;
      for (std::size_t i = run.firstIndex; i < run.lastIndex; ++i) {
        const Entity child = run.children[i];
        const auto* lengths = impl.registry().try_get<SourceNodeLengths>(child);
        if (lengths == nullptr) {
          continue;
        }
        const std::size_t cStart = cursor;
        const std::size_t cEnd = cursor + lengths->totalBytes;
        cursor = cEnd;
        if (ChildCanBeKeptAsPlaceholder(impl, run, child, cStart, cEnd, editStart, editEnd)) {
          flushNonKept();
          if (pendingKept.empty()) {
            keptStart = cStart;
          }
          keptEnd = cEnd;
          pendingKept.push_back(child);
        } else {
          FlushKeptBatch(run, pendingKept, keptStart, keptEnd);
          if (!hasNonKept) {
            nonKeptStart = cStart;
            hasNonKept = true;
          }
          nonKeptEnd = cEnd;
        }
      }
      flushNonKept();
      FlushKeptBatch(run, pendingKept, keptStart, keptEnd);
    }
  }
  run.wrappedText = run.wrappedPrefix + run.runText + "</" + run.runTag + ">";
}

std::string ReconstructAcceptedRunBytes(const SourceViewImpl& impl, const SiblingRun& run,
                                        std::vector<std::size_t>* keptNewStarts = nullptr) {
  std::string out;
  const std::size_t bodyStart = run.wrappedPrefix.size();
  const std::size_t bodyEnd = bodyStart + run.runText.size();
  std::size_t cursor = bodyStart;
  for (const KeptPlaceholder& kept : run.kept) {
    if (kept.wrappedStart > cursor) {
      out.append(run.wrappedText.substr(cursor, kept.wrappedStart - cursor));
    }
    if (keptNewStarts != nullptr) {
      keptNewStarts->push_back(run.docStart + out.size());
    }
    out.append(impl.sourceText.substr(kept.docStart, kept.docEnd - kept.docStart));
    cursor = kept.wrappedEnd;
  }
  if (cursor < bodyEnd) {
    out.append(run.wrappedText.substr(cursor, bodyEnd - cursor));
  }
  return out;
}

/// The accepted text of \p run without the nodes that its placeholders stand for.
std::string OldTextWithoutKept(const SourceViewImpl& impl, const SiblingRun& run) {
  std::string text;
  std::size_t cursor = run.docStart;
  for (const KeptPlaceholder& kept : run.kept) {
    const std::size_t end = std::min(kept.docStart, run.docEnd);
    if (end > cursor) {
      text.append(impl.sourceText, cursor, end - cursor);
    }
    cursor = std::max(cursor, kept.docEnd);
  }
  if (run.docEnd > cursor) {
    text.append(impl.sourceText, cursor, run.docEnd - cursor);
  }
  return text;
}

/// Whether \p run, which was parsed without an error, can add references to entities.
bool CanAddEntityReferences(const SourceViewImpl& impl, const SiblingRun& run) {
  std::vector<std::string_view> newReferences;
  if (impl.hasDoctypeOrEntities) {
    AppendCustomReferences(run.runText, newReferences);
  }
  if (newReferences.empty()) {
    return false;
  }
  const std::string oldText = OldTextWithoutKept(impl, run);
  std::vector<std::string_view> oldReferences = CustomReferencesInMarkup(oldText);
  std::ranges::sort(newReferences);
  std::ranges::sort(oldReferences);
  return !std::ranges::includes(oldReferences, newReferences);
}

/// Check that the document with \p run can be opened with the limits for references to entities.
/// They count for the whole text, and \p run is only a part of it. An edit without a reference can
/// add some too: it can remove the start of a comment, or complete a draft.
bool CheckEntityReferences(SourceViewImpl& impl, const SiblingRun& run,
                           SourceEditResult& outResult) {
  if (!CanAddEntityReferences(impl, run)) {
    return true;
  }
  const std::size_t end =
      run.kept.empty() ? run.docEnd : std::max(run.docEnd, run.kept.back().docEnd);
  std::string candidate = impl.sourceText;
  candidate.replace(run.docStart, end - run.docStart, ReconstructAcceptedRunBytes(impl, run));
  impl.bytesRead += candidate.size();
  const auto parsed = xml::XMLParser::Parse(candidate, BuildFragmentXmlOptions(impl));
  if (parsed.hasError() && IsLimit(parsed.error().kind)) {
    RecordDiagnosticFailure(ErrorInEdit(parsed.error().reason, parsed.error().kind), outResult);
    return false;
  }
  return true;
}

/// \ref CheckRoomInAcceptedText for \p run.
bool CheckRoomForRun(const SourceViewImpl& impl, const SiblingRun& run,
                     SourceEditResult& outResult) {
  std::size_t oldSize = run.docEnd - run.docStart;
  std::size_t newSize = run.runText.size();
  for (const KeptPlaceholder& kept : run.kept) {
    const std::size_t keptSize = kept.docEnd - kept.docStart;
    newSize = newSize - (kept.wrappedEnd - kept.wrappedStart) + keptSize;
    oldSize += kept.behindRun ? keptSize : 0;
  }
  return CheckRoomInAcceptedText(impl, oldSize, newSize, outResult);
}

/// Check the limits that count for the whole text, and not only for \p run.
bool CheckLimitsOfText(SourceViewImpl& impl, const SiblingRun& run, SourceEditResult& outResult) {
  return CheckEntityReferences(impl, run, outResult) && CheckRoomForRun(impl, run, outResult);
}

void ShiftLeadingPointDraftIfInsertedBefore(SourceDraftList& drafts, std::size_t sliceStart,
                                            std::size_t editDocStart, std::size_t editDocEnd,
                                            std::size_t replacementSize,
                                            bool insertBeforePointDraft) {
  if (!insertBeforePointDraft || editDocStart != sliceStart || editDocEnd != sliceStart ||
      replacementSize == 0) {
    return;
  }
  for (SourceDraft& draft : drafts.mutableEntries()) {
    if (draft.start == sliceStart && draft.end == sliceStart) {
      draft.start += replacementSize;
      draft.end = draft.start;
    }
  }
}

void ShiftDraftsForAcceptedRun(SourceDraftList& drafts, const SiblingRun& run,
                               std::span<const std::size_t> keptNewStarts, std::size_t acceptedSize,
                               std::size_t editDocStart, std::size_t editDocEnd,
                               std::size_t replacementSize, bool insertBeforePointDraft) {
  const std::size_t oldLen = run.docEnd - run.docStart;
  if (run.kept.empty() || keptNewStarts.size() != run.kept.size()) {
    drafts.shiftAfterDocumentEdit(run.docStart, oldLen, acceptedSize, insertBeforePointDraft);
    if (oldLen > 0) {
      ShiftLeadingPointDraftIfInsertedBefore(drafts, run.docStart, editDocStart, editDocEnd,
                                             replacementSize, insertBeforePointDraft);
    }
    return;
  }
  const std::ptrdiff_t totalDelta =
      static_cast<std::ptrdiff_t>(acceptedSize) - static_cast<std::ptrdiff_t>(oldLen);
  for (SourceDraft& draft : drafts.mutableEntries()) {
    if (draft.start >= run.docEnd) {
      draft.start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.start) + totalDelta);
      draft.end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.end) + totalDelta);
      continue;
    }
    for (std::size_t i = 0; i < run.kept.size(); ++i) {
      if (draft.start >= run.kept[i].docStart && draft.end <= run.kept[i].docEnd) {
        const std::ptrdiff_t keptDelta = static_cast<std::ptrdiff_t>(keptNewStarts[i]) -
                                         static_cast<std::ptrdiff_t>(run.kept[i].docStart);
        draft.start =
            static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.start) + keptDelta);
        draft.end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.end) + keptDelta);
        break;
      }
    }
  }
  if (oldLen > 0) {
    ShiftLeadingPointDraftIfInsertedBefore(drafts, run.docStart, editDocStart, editDocEnd,
                                           replacementSize, insertBeforePointDraft);
  }
  drafts.joinTouching();
}

std::size_t RangeByteLength(const std::optional<SourceRange>& range) {
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return 0;
  }
  return *range->end.offset - *range->start.offset;
}

struct PendingCommitState {
  std::vector<TreeChange> changes;
  std::vector<std::pair<Entity, SourceNodeLengths>> lengthUpdates;
  /// Elements whose values are read again with everything inside of them. For a tree of new
  /// elements only its root is listed.
  std::vector<std::pair<Entity, bool>> toProject;
  /// Elements that got, lost or changed a child node. Only their own text or style sheet is read
  /// again: \ref toProject has the new children and those that moved here from another parent.
  std::vector<Entity> changedParents;
  std::unordered_set<Entity> matchedOld;
  /// New nodes. None has a child before the changes are made.
  std::vector<Entity> created;
  /// Whether \ref changes has a processing instruction in front of the root element.
  bool changesPrologInstructions = false;
  std::uint64_t nodesCompared = 0;  ///< See \ref SourceView::nodesComparedForTesting.
};

/// Make the changes of \p state. If the document refuses them, free the new nodes.
Expected<void, TreeChangeError> ExecuteChanges(Registry& reg, PendingCommitState& state) {
  Expected<void, TreeChangeError> result = donner::components::TryTreeChanges(reg, state.changes);
  if (result.has_value()) {
    return result;
  }
  for (const Entity created : state.created) {
    const EntityHandle node(reg, created);
    // INVARIANT: Without this mark, the collector takes the node for one that its creator still
    // uses. A refused group changes nothing, so the node has no parent and no children.
    node.emplace_or_replace<components::CreatedRootComponent>();
    node.get_or_emplace<components::NodeLifetimeComponent>().markDetached(created);
    components::NodeLifetimeCollector::CollectReleased(node);
  }
  state.created.clear();
  return result;
}

SourceNodeLengths LengthsForParsedNode(const xml::XMLNode& parsed, const SiblingRun& run,
                                       PendingCommitState& state) {
  const auto nodeLoc = parsed.getNodeLocation();
  if (!nodeLoc.has_value() || !nodeLoc->start.offset.has_value() ||
      !nodeLoc->end.offset.has_value()) {
    return SourceNodeLengths{.fromEntityExpansion = StartsInsideEntity(parsed)};
  }
  const std::size_t wStart = *nodeLoc->start.offset;
  const std::size_t wEnd = *nodeLoc->end.offset;
  // INVARIANT: Placeholders have the order of the text and do not overlap, so those in the node are
  // neighbors.
  const auto first = std::ranges::partition_point(run.kept, [&](const KeptPlaceholder& kept) {
    ++state.nodesCompared;
    return kept.wrappedStart < wStart;
  });
  const auto last = std::partition_point(first, run.kept.end(), [&](const KeptPlaceholder& kept) {
    ++state.nodesCompared;
    return kept.wrappedEnd <= wEnd;
  });
  const std::ptrdiff_t delta = run.keptDeltas[static_cast<std::size_t>(last - run.kept.begin())] -
                               run.keptDeltas[static_cast<std::size_t>(first - run.kept.begin())];
  SourceNodeLengths lengths;
  lengths.totalBytes = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(wEnd - wStart) + delta);
  if (parsed.type() == xml::XMLNode::Type::Element) {
    lengths.openingTagBytes = RangeByteLength(parsed.getOpeningTagLocation());
    lengths.closingTagBytes = RangeByteLength(parsed.getClosingTagLocation());
  }
  return lengths;
}

void CopyAttributes(const xml::XMLNode& from, xml::XMLNode& to) {
  for (const xml::XMLQualifiedNameRef& name : from.attributes()) {
    if (const std::optional<RcString> value = from.getAttribute(name)) {
      to.setAttribute(name, *value);
    }
  }
}

xml::XMLNode MakeNodeLike(xml::XMLDocument& dstDoc, const xml::XMLNode& src) {
  switch (src.type()) {
    case xml::XMLNode::Type::Element: {
      xml::XMLNode el = xml::XMLNode::CreateElementNode(dstDoc, src.tagName());
      CopyAttributes(src, el);
      return el;
    }
    case xml::XMLNode::Type::Data:
      return xml::XMLNode::CreateDataNode(dstDoc, src.value().value_or(RcString("")));
    case xml::XMLNode::Type::CData:
      return xml::XMLNode::CreateCDataNode(dstDoc, src.value().value_or(RcString("")));
    case xml::XMLNode::Type::Comment:
      return xml::XMLNode::CreateCommentNode(dstDoc, src.value().value_or(RcString("")));
    case xml::XMLNode::Type::ProcessingInstruction:
      return xml::XMLNode::CreateProcessingInstructionNode(dstDoc, src.tagName().name,
                                                           src.value().value_or(RcString("")));
    case xml::XMLNode::Type::XMLDeclaration: {
      xml::XMLNode decl = xml::XMLNode::CreateXMLDeclarationNode(dstDoc);
      CopyAttributes(src, decl);
      return decl;
    }
    case xml::XMLNode::Type::DocType:
      return xml::XMLNode::CreateDocTypeNode(dstDoc, src.value().value_or(RcString("")));
    case xml::XMLNode::Type::Document: break;
  }
  return xml::XMLNode::CreateDataNode(dstDoc, "");
}

/// Create a node like \p src without its children.
Entity CreateNodeOfType(xml::XMLDocument& dstDoc, const xml::XMLNode& src,
                        PendingCommitState& state) {
  const Entity created = MakeNodeLike(dstDoc, src).entityHandle().entity();
  state.created.push_back(created);
  return created;
}

/// The children of the parsed element \p parent that the document keeps. As in a new document, a
/// document type declaration in the content of an element has no node.
std::vector<xml::XMLNode> CollectParsedChildren(const xml::XMLNode& parent) {
  std::vector<xml::XMLNode> children;
  for (std::optional<xml::XMLNode> child = parent.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::DocType) {
      children.push_back(*child);
    }
  }
  return children;
}

/// A parsed node whose copy still needs some of its children.
struct NodeToClone {
  Entity created = entt::null;
  std::vector<xml::XMLNode> children;  ///< Children of the parsed node.
  std::size_t next = 0;                ///< The children in front of this one have a copy.
};

NodeToClone CloneWithoutChildren(xml::XMLDocument& dstDoc, const xml::XMLNode& parsed,
                                 const SiblingRun& run, PendingCommitState& state) {
  const Entity created = CreateNodeOfType(dstDoc, parsed, state);
  state.lengthUpdates.push_back({created, LengthsForParsedNode(parsed, run, state)});
  return NodeToClone{.created = created,
                     .children = parsed.type() == xml::XMLNode::Type::Element
                                     ? CollectParsedChildren(parsed)
                                     : std::vector<xml::XMLNode>()};
}

/// Copy \p parsed with everything in it. The nodes of a placeholder move into the copy.
Entity CloneParsedSubtree(xml::XMLDocument& dstDoc, const xml::XMLNode& parsed,
                          const SiblingRun& run, PendingCommitState& state) {
  Registry& reg = dstDoc.registry();
  // INVARIANT: No recursion here. The limit for the depth of a document can be raised.
  std::vector<NodeToClone> open{CloneWithoutChildren(dstDoc, parsed, run, state)};
  const Entity copy = open.front().created;
  while (!open.empty()) {
    NodeToClone& parent = open.back();
    if (parent.next < parent.children.size()) {
      const xml::XMLNode child = parent.children[parent.next++];
      if (const KeptPlaceholder* kept = FindKept(child, run)) {
        state.changedParents.push_back(reg.get<TreeComponent>(kept->entities.front()).parent());
        for (const Entity keptEntity : kept->entities) {
          state.matchedOld.insert(keptEntity);
          state.changes.push_back(TreeChange::InsertNode(EntityHandle(reg, parent.created),
                                                         EntityHandle(reg, keptEntity)));
        }
      } else {
        open.push_back(CloneWithoutChildren(dstDoc, child, run, state));
      }
      continue;
    }
    const Entity done = parent.created;
    open.pop_back();
    if (!open.empty()) {
      state.changes.push_back(
          TreeChange::InsertNode(EntityHandle(reg, open.back().created), EntityHandle(reg, done)));
    }
  }
  if (parsed.type() == xml::XMLNode::Type::Element) {
    state.toProject.push_back({copy, true});
  }
  return copy;
}

bool IsStyleReprojectAttr(const xml::XMLQualifiedNameRef& name) {
  return name.namespacePrefix.empty() &&
         (name.name == "type" || name.name == "media" || name.name == "disabled");
}

void RecordAttrChangeFlags(const xml::XMLQualifiedNameRef& name, bool isStyleElement,
                           bool& nsChanged, bool& styleAttrChanged) {
  if (IsNamespaceAttr(name)) {
    nsChanged = true;
  }
  if (isStyleElement && IsStyleReprojectAttr(name)) {
    styleAttrChanged = true;
  }
}

void DiffAttributes(Registry& reg, Entity entity, const xml::XMLNode& parsed,
                    PendingCommitState& state) {
  const auto existing = xml::XMLNode::TryCast(EntityHandle(reg, entity));
  if (!existing.has_value()) {
    return;
  }
  const bool isStyleElement = existing->tagName().name == "style";
  bool nsChanged = false;
  bool styleAttrChanged = false;
  for (const xml::XMLQualifiedNameRef& name : existing->attributes()) {
    if (!parsed.getAttribute(name).has_value()) {
      RecordAttrChangeFlags(name, isStyleElement, nsChanged, styleAttrChanged);
      state.changes.push_back(TreeChange::RemoveAttribute(EntityHandle(reg, entity), name));
    }
  }
  for (const xml::XMLQualifiedNameRef& name : parsed.attributes()) {
    const std::optional<RcString> nextVal = parsed.getAttribute(name);
    if (nextVal.has_value() && existing->getAttribute(name) != nextVal) {
      RecordAttrChangeFlags(name, isStyleElement, nsChanged, styleAttrChanged);
      state.changes.push_back(TreeChange::SetAttribute(EntityHandle(reg, entity), name, *nextVal));
    }
  }
  if (styleAttrChanged) {
    state.toProject.push_back({entity, true});
  } else if (nsChanged) {
    state.toProject.push_back({entity, false});
  }
}

/// An element whose children have to be compared with those of a parsed element.
struct ChildrenToDiff {
  xml::XMLNode parsedParent;
  Entity oldParent = entt::null;  ///< Parent of the children before the changes.
  Entity newParent = entt::null;  ///< Their parent when the changes for them are made.
};

/// Whether \p a and \p b both have an ID, and not the same one.
bool HaveDifferentIds(const xml::XMLNode& a, const xml::XMLNode& b) {
  const std::optional<RcString> idOfA = a.getAttribute("id");
  const std::optional<RcString> idOfB = b.getAttribute("id");
  return idOfA.has_value() && idOfB.has_value() && *idOfA != *idOfB;
}

bool MatchSameTagOrValue(Registry& reg, Entity oldEntity, const xml::XMLNode& parsed) {
  const auto oldNode = xml::XMLNode::TryCast(EntityHandle(reg, oldEntity));
  if (!oldNode.has_value() || oldNode->type() != parsed.type()) {
    return false;
  }
  if (parsed.type() == xml::XMLNode::Type::Element) {
    return oldNode->tagName().toString() == parsed.tagName().toString() &&
           !HaveDifferentIds(*oldNode, parsed);
  }
  if (parsed.type() == xml::XMLNode::Type::ProcessingInstruction) {
    return oldNode->tagName().name == parsed.tagName().name;
  }
  return true;
}

/// Change \p oldEntity to \p parsed. The children of an element are left to the caller.
std::optional<ChildrenToDiff> DiffMatchedNode(xml::XMLDocument& dstDoc, Entity oldEntity,
                                              const xml::XMLNode& parsed, const SiblingRun& run,
                                              PendingCommitState& state) {
  Registry& reg = dstDoc.registry();
  state.matchedOld.insert(oldEntity);
  state.lengthUpdates.push_back({oldEntity, LengthsForParsedNode(parsed, run, state)});
  if (parsed.type() == xml::XMLNode::Type::Element) {
    DiffAttributes(reg, oldEntity, parsed, state);
    return ChildrenToDiff{.parsedParent = parsed, .oldParent = oldEntity, .newParent = oldEntity};
  }
  const std::optional<RcString> nextVal = parsed.value();
  const auto oldNode = xml::XMLNode::TryCast(EntityHandle(reg, oldEntity));
  if (nextVal.has_value() && (!oldNode.has_value() || oldNode->value() != nextVal)) {
    state.changes.push_back(TreeChange::ReplaceText(EntityHandle(reg, oldEntity), *nextVal));
    if (const Entity parent = reg.get<TreeComponent>(oldEntity).parent(); parent != entt::null) {
      state.changedParents.push_back(parent);
    }
  }
  return std::nullopt;
}

void AppendUnmatchedRemovals(Registry& reg, Entity parent, std::span<const Entity> oldEntities,
                             PendingCommitState& state) {
  bool removedAny = false;
  for (const Entity oldEntity : oldEntities) {
    if (!state.matchedOld.contains(oldEntity)) {
      state.changes.push_back(
          TreeChange::RemoveNode(EntityHandle(reg, parent), EntityHandle(reg, oldEntity)));
      removedAny = true;
    }
  }
  if (removedAny) {
    state.changedParents.push_back(parent);
  }
}

bool SameElementAttributes(const xml::XMLNode& a, const xml::XMLNode& b) {
  const auto aAttrs = a.attributes();
  const auto bAttrs = b.attributes();
  if (aAttrs.size() != bAttrs.size()) {
    return false;
  }
  for (const xml::XMLQualifiedNameRef& name : aAttrs) {
    if (a.getAttribute(name) != b.getAttribute(name)) {
      return false;
    }
  }
  return true;
}

bool ExactNodeMatch(Registry& reg, Entity oldEntity, const xml::XMLNode& parsed) {
  const auto oldNode = xml::XMLNode::TryCast(EntityHandle(reg, oldEntity));
  if (!oldNode.has_value() || oldNode->type() != parsed.type()) {
    return false;
  }
  if (parsed.type() == xml::XMLNode::Type::Element) {
    return oldNode->tagName().toString() == parsed.tagName().toString() &&
           SameElementAttributes(*oldNode, parsed);
  }
  if (parsed.type() == xml::XMLNode::Type::ProcessingInstruction) {
    return oldNode->tagName().name == parsed.tagName().name && oldNode->value() == parsed.value();
  }
  return oldNode->value() == parsed.value();
}

void MatchPrefixAndSuffix(Registry& reg, std::span<const Entity> oldSlice,
                          std::span<const xml::XMLNode> newNodes, const SiblingRun& run,
                          std::vector<std::optional<std::size_t>>& matchOfNew,
                          std::vector<bool>& matchedOld) {
  std::size_t oldFront = 0;
  std::size_t newFront = 0;
  // INVARIANT: Leave out the nodes of placeholders, which \p matchedOld has from the start. They
  // can move into another parent, and an equal new node must not take their place.
  while (oldFront < oldSlice.size() && newFront < newNodes.size() && !matchedOld[oldFront] &&
         !ParseKeepIndex(newNodes[newFront], run).has_value() &&
         ExactNodeMatch(reg, oldSlice[oldFront], newNodes[newFront])) {
    matchOfNew[newFront] = oldFront;
    matchedOld[oldFront] = true;
    ++oldFront;
    ++newFront;
  }
  std::size_t oldBack = oldSlice.size();
  std::size_t newBack = newNodes.size();
  while (oldBack > oldFront && newBack > newFront && !matchedOld[oldBack - 1] &&
         !ParseKeepIndex(newNodes[newBack - 1], run).has_value() &&
         ExactNodeMatch(reg, oldSlice[oldBack - 1], newNodes[newBack - 1])) {
    --oldBack;
    --newBack;
    matchOfNew[newBack] = oldBack;
    matchedOld[oldBack] = true;
  }
}

/// Whether the nodes of \p kept are in \p oldSlice, which has neighbors with the same parent.
bool IsKeptInSlice(const Registry& reg, const KeptPlaceholder& kept,
                   std::span<const Entity> oldSlice) {
  return !kept.behindRun && !oldSlice.empty() &&
         reg.get<TreeComponent>(kept.entities.front()).parent() ==
             reg.get<TreeComponent>(oldSlice.front()).parent();
}

/// Set the flags of the nodes of \p kept in \p oldSlice to \p value. Placeholders have the order of
/// the source, so the search goes on at \p cursor and reads \p oldSlice only once.
void SetFlagsOfKept(const KeptPlaceholder& kept, std::span<const Entity> oldSlice, bool value,
                    std::vector<bool>& flags, std::size_t& cursor) {
  for (const Entity keptEntity : kept.entities) {
    while (cursor < oldSlice.size() && oldSlice[cursor] != keptEntity) {
      ++cursor;
    }
    if (cursor < oldSlice.size()) {
      flags[cursor] = value;
      ++cursor;
    }
  }
}

/// Mark the kept nodes of \p oldSlice as matched. Those that are not in \p newNodes move into
/// another parent, so nothing can be placed next to them, and they count as placed.
void MarkKeptInPlan(const Registry& reg, std::span<const Entity> oldSlice,
                    std::span<const xml::XMLNode> newNodes, const SiblingRun& run,
                    std::vector<bool>& matchedOld, std::vector<bool>& placedOld) {
  std::size_t cursor = 0;
  for (const KeptPlaceholder& kept : run.kept) {
    if (IsKeptInSlice(reg, kept, oldSlice)) {
      SetFlagsOfKept(kept, oldSlice, true, matchedOld, cursor);
    }
  }
  placedOld = matchedOld;
  cursor = 0;
  for (const xml::XMLNode& newNode : newNodes) {
    if (const KeptPlaceholder* kept = FindKept(newNode, run);
        kept != nullptr && IsKeptInSlice(reg, *kept, oldSlice)) {
      SetFlagsOfKept(*kept, oldSlice, false, placedOld, cursor);
    }
  }
}

/// Nodes with the same ID that have no match yet, in document order.
struct NodesWithId {
  std::vector<std::size_t> indices;
  std::size_t next = 0;  ///< The nodes in front of this one have a match.
};

/// What a node needs to be matched by its ID, or `std::nullopt` if it has none.
std::optional<std::string> IdKey(const xml::XMLNode& node, bool requireSameTag) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }
  const std::optional<RcString> id = node.getAttribute("id");
  if (!id.has_value() || id->empty()) {
    return std::nullopt;
  }
  // INVARIANT: A tag name has no space in it, so two different pairs never give the same key.
  return requireSameTag ? node.tagName().toString() + " " + id->str() : id->str();
}

std::unordered_map<std::string, NodesWithId> BuildUnmatchedIdMap(
    Registry& reg, std::span<const Entity> oldSlice, const std::vector<bool>& matchedOld,
    bool requireSameTag) {
  std::unordered_map<std::string, NodesWithId> byId;
  for (std::size_t oi = 0; oi < oldSlice.size(); ++oi) {
    if (matchedOld[oi]) {
      continue;
    }
    const auto oldNode = xml::XMLNode::TryCast(EntityHandle(reg, oldSlice[oi]));
    if (!oldNode.has_value()) {
      continue;
    }
    if (const std::optional<std::string> key = IdKey(*oldNode, requireSameTag)) {
      byId[*key].indices.push_back(oi);
    }
  }
  return byId;
}

void MatchByIdInOrder(Registry& reg, std::span<const Entity> oldSlice,
                      std::span<const xml::XMLNode> newNodes, const SiblingRun& run,
                      bool requireSameTag, std::vector<std::optional<std::size_t>>& matchOfNew,
                      std::vector<bool>& matchedOld, PendingCommitState& state) {
  auto byId = BuildUnmatchedIdMap(reg, oldSlice, matchedOld, requireSameTag);
  for (std::size_t ni = 0; ni < newNodes.size(); ++ni) {
    if (matchOfNew[ni].has_value() || ParseKeepIndex(newNodes[ni], run).has_value()) {
      continue;
    }
    const std::optional<std::string> key = IdKey(newNodes[ni], requireSameTag);
    const auto it = key.has_value() ? byId.find(*key) : byId.end();
    if (it == byId.end() || it->second.next == it->second.indices.size()) {
      continue;
    }
    ++state.nodesCompared;
    const std::size_t oi = it->second.indices[it->second.next++];
    matchOfNew[ni] = oi;
    matchedOld[oi] = true;
  }
}

/// The only index from \p begin to \p end that fulfills \p condition, or `std::nullopt`.
template <typename Condition>
std::optional<std::size_t> FindOnlyIndex(std::size_t begin, std::size_t end,
                                         const Condition& condition) {
  std::optional<std::size_t> found;
  for (std::size_t i = begin; i < end; ++i) {
    if (condition(i)) {
      if (found.has_value()) {
        return std::nullopt;
      }
      found = i;
    }
  }
  return found;
}

/// Whether \p node is an element that has children.
bool IsElementWithChildren(const std::optional<xml::XMLNode>& node) {
  return node.has_value() && node->type() == xml::XMLNode::Type::Element &&
         node->firstChild().has_value();
}

/// Match an element that got another name next to other changes: the only element with children
/// between two matched nodes, before and after the edit. Its children then stay the same nodes, as
/// if the name were the only change.
void MatchRenamedParents(Registry& reg, std::span<const Entity> oldSlice,
                         std::span<const xml::XMLNode> newNodes,
                         std::vector<std::optional<std::size_t>>& matchOfNew,
                         std::vector<bool>& matchedOld) {
  const auto oldNode = [&](std::size_t oi) {
    return xml::XMLNode::TryCast(EntityHandle(reg, oldSlice[oi]));
  };
  const auto matchBetween = [&](std::size_t oldStart, std::size_t oldEnd, std::size_t newStart,
                                std::size_t newEnd) {
    const std::optional<std::size_t> newIndex = FindOnlyIndex(
        newStart, newEnd, [&](std::size_t ni) { return IsElementWithChildren(newNodes[ni]); });
    if (!newIndex.has_value()) {
      return;
    }
    const std::optional<std::size_t> oldIndex = FindOnlyIndex(
        oldStart, oldEnd,
        [&](std::size_t oi) { return !matchedOld[oi] && IsElementWithChildren(oldNode(oi)); });
    if (oldIndex.has_value() && !HaveDifferentIds(*oldNode(*oldIndex), newNodes[*newIndex])) {
      matchOfNew[*newIndex] = *oldIndex;
      matchedOld[*oldIndex] = true;
    }
  };
  std::size_t oldStart = 0;
  std::size_t newStart = 0;
  for (std::size_t ni = 0; ni < newNodes.size(); ++ni) {
    if (matchOfNew[ni].has_value()) {
      matchBetween(oldStart, *matchOfNew[ni], newStart, ni);
      // INVARIANT: Never go back in the old nodes, or many moved nodes take quadratic time.
      oldStart = std::max(oldStart, *matchOfNew[ni] + 1);
      newStart = ni + 1;
    }
  }
  matchBetween(oldStart, oldSlice.size(), newStart, newNodes.size());
}

void MatchRemainingNodes(Registry& reg, std::span<const Entity> oldSlice,
                         std::span<const xml::XMLNode> newNodes, const SiblingRun& run,
                         std::vector<std::optional<std::size_t>>& matchOfNew,
                         std::vector<bool>& matchedOld, PendingCommitState& state) {
  MatchByIdInOrder(reg, oldSlice, newNodes, run, true, matchOfNew, matchedOld, state);
  MatchByIdInOrder(reg, oldSlice, newNodes, run, false, matchOfNew, matchedOld, state);
  std::size_t oldScan = 0;
  for (std::size_t ni = 0; ni < newNodes.size(); ++ni) {
    if (matchOfNew[ni].has_value() || ParseKeepIndex(newNodes[ni], run).has_value()) {
      continue;
    }
    ++state.nodesCompared;
    while (oldScan < oldSlice.size() && matchedOld[oldScan]) {
      ++state.nodesCompared;
      ++oldScan;
    }
    if (oldScan < oldSlice.size() && MatchSameTagOrValue(reg, oldSlice[oldScan], newNodes[ni])) {
      matchOfNew[ni] = oldScan;
      matchedOld[oldScan] = true;
      ++oldScan;
    }
  }
  // INVARIANT: Placeholders have no index in the old nodes, so they cannot limit the search.
  if (run.kept.empty()) {
    MatchRenamedParents(reg, oldSlice, newNodes, matchOfNew, matchedOld);
  }
}

/// Replace \p oldEl by a new element like \p newEl. The children are left to the caller.
ChildrenToDiff EmitRenamedElement(xml::XMLDocument& dstDoc, Entity oldEl, const xml::XMLNode& newEl,
                                  const SiblingRun& run, PendingCommitState& state) {
  Registry& reg = dstDoc.registry();
  const Entity replacement = CreateNodeOfType(dstDoc, newEl, state);
  state.matchedOld.insert(oldEl);
  state.lengthUpdates.push_back({replacement, LengthsForParsedNode(newEl, run, state)});
  state.changes.push_back(TreeChange::ReplaceElementKeepingChildren(
      EntityHandle(reg, oldEl), EntityHandle(reg, replacement)));
  state.toProject.push_back({replacement, true});
  return ChildrenToDiff{.parsedParent = newEl, .oldParent = oldEl, .newParent = replacement};
}

void AdvanceUnmatchedOrPlacedCursor(std::span<const Entity> oldSlice,
                                    const std::vector<bool>& matchedOld,
                                    const std::vector<bool>& placedOld, std::size_t& oldCursor) {
  while (oldCursor < oldSlice.size() && (!matchedOld[oldCursor] || placedOld[oldCursor])) {
    ++oldCursor;
  }
}

/// Move the nodes of \p kept into \p targetParent in front of \p ref, unless they are already
/// its children.
bool MoveKeptIntoParent(Registry& reg, const KeptPlaceholder& kept, Entity targetParent,
                        EntityHandle ref, PendingCommitState& state) {
  const Entity oldParent = reg.get<TreeComponent>(kept.entities.front()).parent();
  if (oldParent == targetParent) {
    return false;
  }
  state.changedParents.push_back(oldParent);
  for (const Entity keptEntity : kept.entities) {
    state.changes.push_back(TreeChange::InsertNode(EntityHandle(reg, targetParent),
                                                   EntityHandle(reg, keptEntity), ref));
    // INVARIANT: The namespaces can be others in the new parent, for everything inside too.
    state.toProject.push_back({keptEntity, true});
  }
  return true;
}

/// Neighbors before and after the edit, and how far they are compared.
struct SiblingsDiff {
  Entity targetParent = entt::null;
  std::vector<Entity> oldSlice;
  std::vector<xml::XMLNode> newNodes;
  EntityHandle refAfter;  ///< Node behind the neighbors.
  std::vector<std::optional<std::size_t>> matchOfNew;
  std::vector<bool> matchedOld;
  std::vector<bool> placedOld;
  std::size_t next = 0;  ///< The new nodes in front of this one are done.
  std::size_t oldCursor = 0;
  std::size_t keptScan = 0;
  bool insertedAny = false;
  /// A node of \ref oldSlice whose children are being compared, and the element that has them then.
  std::optional<std::pair<std::size_t, Entity>> unplaced;

  /// The node in front of which the next new node goes.
  EntityHandle nextReference(Registry& reg) const {
    return oldCursor < oldSlice.size() ? EntityHandle(reg, oldSlice[oldCursor]) : refAfter;
  }
};

SiblingsDiff MatchSiblings(Registry& reg, Entity targetParent, std::vector<Entity> oldSlice,
                           std::vector<xml::XMLNode> newNodes, EntityHandle refAfter,
                           const SiblingRun& run, PendingCommitState& state) {
  SiblingsDiff diff;
  diff.targetParent = targetParent;
  diff.oldSlice = std::move(oldSlice);
  diff.newNodes = std::move(newNodes);
  diff.refAfter = refAfter;
  diff.matchOfNew.resize(diff.newNodes.size());
  diff.matchedOld.resize(diff.oldSlice.size(), false);
  MarkKeptInPlan(reg, diff.oldSlice, diff.newNodes, run, diff.matchedOld, diff.placedOld);
  MatchPrefixAndSuffix(reg, diff.oldSlice, diff.newNodes, run, diff.matchOfNew, diff.matchedOld);
  MatchRemainingNodes(reg, diff.oldSlice, diff.newNodes, run, diff.matchOfNew, diff.matchedOld,
                      state);
  return diff;
}

/// Change the old node with the index \p oi to \p newNode. If the result has children to compare,
/// the caller has to do that before the next step of \p diff.
std::optional<ChildrenToDiff> DiffMatchedSibling(xml::XMLDocument& dstDoc, SiblingsDiff& diff,
                                                 std::size_t oi, const xml::XMLNode& newNode,
                                                 const SiblingRun& run, PendingCommitState& state) {
  const Entity oldEntity = diff.oldSlice[oi];
  diff.unplaced = std::pair(oi, oldEntity);
  if (MatchSameTagOrValue(dstDoc.registry(), oldEntity, newNode)) {
    return DiffMatchedNode(dstDoc, oldEntity, newNode, run, state);
  }
  const ChildrenToDiff children = EmitRenamedElement(dstDoc, oldEntity, newNode, run, state);
  diff.unplaced->second = children.newParent;
  return children;
}

/// Move the node of \ref SiblingsDiff::unplaced to its new place if it is not there yet.
void PlaceMatchedSibling(Registry& reg, SiblingsDiff& diff, PendingCommitState& state) {
  const auto [oi, entity] = *std::exchange(diff.unplaced, std::nullopt);
  diff.placedOld[oi] = true;
  if (oi == diff.oldCursor) {
    ++diff.oldCursor;
    return;
  }
  state.changes.push_back(TreeChange::InsertNode(
      EntityHandle(reg, diff.targetParent), EntityHandle(reg, entity), diff.nextReference(reg)));
  diff.insertedAny = true;
}

/// Do the next step of \p diff, which is not done yet.
std::optional<ChildrenToDiff> DiffNextSibling(xml::XMLDocument& dstDoc, SiblingsDiff& diff,
                                              const SiblingRun& run, PendingCommitState& state) {
  Registry& reg = dstDoc.registry();
  if (diff.unplaced.has_value()) {
    PlaceMatchedSibling(reg, diff, state);
    return std::nullopt;
  }
  AdvanceUnmatchedOrPlacedCursor(diff.oldSlice, diff.matchedOld, diff.placedOld, diff.oldCursor);
  const std::size_t ni = diff.next++;
  const xml::XMLNode& newNode = diff.newNodes[ni];
  const EntityHandle ref = diff.nextReference(reg);
  if (const KeptPlaceholder* kept = FindKept(newNode, run)) {
    state.matchedOld.insert(kept->entities.begin(), kept->entities.end());
    if (IsKeptInSlice(reg, *kept, diff.oldSlice)) {
      SetFlagsOfKept(*kept, diff.oldSlice, true, diff.placedOld, diff.keptScan);
    } else if (MoveKeptIntoParent(reg, *kept, diff.targetParent, ref, state)) {
      diff.insertedAny = true;
    }
    return std::nullopt;
  }
  if (diff.matchOfNew[ni].has_value()) {
    return DiffMatchedSibling(dstDoc, diff, *diff.matchOfNew[ni], newNode, run, state);
  }
  const Entity inserted = CloneParsedSubtree(dstDoc, newNode, run, state);
  state.changes.push_back(TreeChange::InsertNode(EntityHandle(reg, diff.targetParent),
                                                 EntityHandle(reg, inserted), ref));
  diff.insertedAny = true;
  return std::nullopt;
}

bool HasKeptChildOf(const Registry& reg, const xml::XMLNode& newEl, Entity oldEl,
                    const SiblingRun& run) {
  for (std::optional<xml::XMLNode> child = newEl.firstChild(); child.has_value();
       child = child->nextSibling()) {
    const std::optional<std::size_t> keepIdx = ParseKeepIndex(*child, run);
    if (!keepIdx.has_value() || *keepIdx >= run.kept.size()) {
      continue;
    }
    for (const Entity keptEntity : run.kept[*keepIdx].entities) {
      if (reg.valid(keptEntity) && reg.get<TreeComponent>(keptEntity).parent() == oldEl) {
        return true;
      }
    }
  }
  return false;
}

/// Mark \p oldEl as kept if \p kept stands for it alone. The placeholder can stand for other nodes,
/// such as those behind the run. Then the bytes of \p oldEl are gone, and it has to go too.
bool TryKeepSingleNode(Entity oldEl, const KeptPlaceholder& kept, PendingCommitState& state) {
  if (kept.entities.size() != 1 || kept.entities.front() != oldEl) {
    return false;
  }
  state.matchedOld.insert(oldEl);
  return true;
}

/// Change \p oldEl, the only node, to \p newEl, the only node after the edit. Children that still
/// have to be compared go to \p children.
bool TryDiffSingleReplacement(xml::XMLDocument& dstDoc, Entity oldEl, const xml::XMLNode& newEl,
                              const SiblingRun& run, PendingCommitState& state,
                              std::optional<ChildrenToDiff>& children) {
  Registry& reg = dstDoc.registry();
  if (const KeptPlaceholder* kept = FindKept(newEl, run)) {
    return TryKeepSingleNode(oldEl, *kept, state);
  }
  if (MatchSameTagOrValue(reg, oldEl, newEl)) {
    children = DiffMatchedNode(dstDoc, oldEl, newEl, run, state);
    return true;
  }
  const auto oldXml = xml::XMLNode::TryCast(EntityHandle(reg, oldEl));
  if (!oldXml.has_value() || oldXml->type() != xml::XMLNode::Type::Element ||
      newEl.type() != xml::XMLNode::Type::Element) {
    return false;
  }
  const bool keepsChildren = (run.wrapsSingleOpeningTag && oldEl == run.wrappedElement) ||
                             HasKeptChildOf(reg, newEl, oldEl, run) ||
                             (oldXml->firstChild().has_value() && newEl.firstChild().has_value());
  if (!keepsChildren) {
    return false;
  }
  children = EmitRenamedElement(dstDoc, oldEl, newEl, run, state);
  return true;
}

/// Start to compare \p children. The rest of the work is added to \p open.
void StartDiffOfChildren(xml::XMLDocument& dstDoc, std::optional<ChildrenToDiff> children,
                         const SiblingRun& run, PendingCommitState& state,
                         std::vector<SiblingsDiff>& open) {
  Registry& reg = dstDoc.registry();
  while (children.has_value()) {
    const ChildrenToDiff current = *std::exchange(children, std::nullopt);
    std::vector<Entity> oldChildren = CollectChildren(reg, current.oldParent);
    std::vector<xml::XMLNode> newChildren = CollectParsedChildren(current.parsedParent);
    if (newChildren.size() != 1 || oldChildren.size() != 1 ||
        !TryDiffSingleReplacement(dstDoc, oldChildren[0], newChildren[0], run, state, children)) {
      open.push_back(MatchSiblings(reg, current.newParent, std::move(oldChildren),
                                   std::move(newChildren), EntityHandle(), run, state));
    }
  }
}

void BuildRunDiff(xml::XMLDocument& dstDoc, const xml::XMLNode& parsedRunRoot,
                  const SiblingRun& run, PendingCommitState& state) {
  Registry& reg = dstDoc.registry();
  std::vector<Entity> oldSlice(run.children.begin() + static_cast<std::ptrdiff_t>(run.firstIndex),
                               run.children.begin() + static_cast<std::ptrdiff_t>(run.lastIndex));
  const EntityHandle refAfter = run.lastIndex < run.children.size()
                                    ? EntityHandle(reg, run.children[run.lastIndex])
                                    : EntityHandle();
  std::vector<xml::XMLNode> newNodes = CollectParsedChildren(parsedRunRoot);
  // INVARIANT: No recursion here. The limit for the depth of a document can be raised.
  std::vector<SiblingsDiff> open;
  std::optional<ChildrenToDiff> children;
  if (newNodes.size() != 1 || oldSlice.size() != 1 ||
      !TryDiffSingleReplacement(dstDoc, oldSlice[0], newNodes[0], run, state, children)) {
    open.push_back(MatchSiblings(reg, run.parent, std::move(oldSlice), std::move(newNodes),
                                 refAfter, run, state));
  }
  StartDiffOfChildren(dstDoc, std::move(children), run, state, open);
  while (!open.empty()) {
    SiblingsDiff& diff = open.back();
    if (diff.next < diff.newNodes.size() || diff.unplaced.has_value()) {
      StartDiffOfChildren(dstDoc, DiffNextSibling(dstDoc, diff, run, state), run, state, open);
      continue;
    }
    if (diff.insertedAny) {
      state.changedParents.push_back(diff.targetParent);
    }
    AppendUnmatchedRemovals(reg, diff.targetParent, diff.oldSlice, state);
    open.pop_back();
  }
}

void RecordDraft(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                 std::string replacement,
                 std::span<const std::pair<std::size_t, std::size_t>> foldedDraftRanges,
                 const ParseDiagnostic& diagnostic, bool limitExceeded,
                 SourceEditResult& outResult) {
  for (const auto& [start, end] : foldedDraftRanges) {
    impl.drafts.eraseDraftExact(start, end);
  }
  SourceDraft draft;
  draft.start = docStart;
  draft.end = docEnd;
  draft.text = std::move(replacement);
  draft.diagnostic = diagnostic;
  draft.limitExceeded = limitExceeded;
  draft.state = DraftStateAfter(outResult.failureReason);
  impl.drafts.insertOrMerge(impl.sourceText, std::move(draft));
  if (impl.drafts.empty()) {
    outResult.accepted = true;
    outResult.keptAsDraft = false;
    outResult.limitExceeded = false;
    outResult.diagnostic = std::nullopt;
    outResult.sourceVersion = impl.sourceVersion;
    return;
  }
  outResult.keptAsDraft = true;
  outResult.limitExceeded = limitExceeded;
  outResult.diagnostic = diagnostic;
  outResult.sourceVersion = impl.sourceVersion;
}

void EraseActiveFoldedDrafts(SourceViewImpl& impl) {
  for (const auto& [start, end] : impl.activeFoldedDrafts) {
    impl.drafts.eraseDraftExact(start, end);
  }
  impl.activeFoldedDrafts.clear();
}

void EraseDraftsOutsideKept(SourceDraftList& drafts, const SiblingRun& run) {
  if (run.kept.empty()) {
    drafts.eraseWithin(run.docStart, run.docEnd);
    return;
  }
  std::size_t cursor = run.docStart;
  for (const KeptPlaceholder& kept : run.kept) {
    if (kept.docStart > cursor) {
      drafts.eraseWithin(cursor, kept.docStart);
    }
    cursor = std::max(cursor, kept.docEnd);
  }
  if (run.docEnd > cursor) {
    drafts.eraseWithin(cursor, run.docEnd);
  }
}

/// Each parent of \ref PendingCommitState::changedParents once, but none whose contents are read
/// with \p elements, where the value is whether the contents are read.
std::vector<Entity> ParentsToRead(const PendingCommitState& state,
                                  const std::unordered_map<Entity, bool>& elements) {
  std::vector<Entity> parents;
  std::unordered_set<Entity> found;
  for (const Entity parent : state.changedParents) {
    const auto element = elements.find(parent);
    const bool isRead = element != elements.end() && element->second;
    if (!isRead && found.insert(parent).second) {
      parents.push_back(parent);
    }
  }
  return parents;
}

std::optional<ParseDiagnostic> ProjectPendingElements(SourceViewImpl& impl,
                                                      const PendingCommitState& state,
                                                      std::span<const xml::XMLSourceDelta> deltas) {
  Registry& reg = impl.registry();
  std::vector<Entity> order;
  std::unordered_map<Entity, bool> deduped;
  order.reserve(state.toProject.size());
  deduped.reserve(state.toProject.size());
  for (const auto& [entity, contentsReparsed] : state.toProject) {
    auto [it, inserted] = deduped.emplace(entity, contentsReparsed);
    if (inserted) {
      order.push_back(entity);
    } else {
      it->second = it->second || contentsReparsed;
    }
  }
  std::optional<ParseDiagnostic> firstDiagnostic;
  const auto project = [&](Entity entity, bool contentsReparsed, bool withDescendants) {
    // INVARIANT: The old parent of a node that moved can be removed. It has no namespace then.
    if (!components::IsEntityAttachedToDocument(reg, entity)) {
      return;
    }
    if (const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(reg, entity))) {
      if (std::optional<ParseDiagnostic> diag =
              impl.projectElementSubtree(*xmlNode, contentsReparsed, deltas, withDescendants);
          diag.has_value() && !firstDiagnostic.has_value()) {
        firstDiagnostic = std::move(diag);
      }
    }
  };
  // INVARIANT: Read the changed parents first. A text that got shorter makes room in the budget for
  // new elements, and without that room the edit would report an error.
  for (const Entity parent : ParentsToRead(state, deduped)) {
    project(parent, /*contentsReparsed=*/true, /*withDescendants=*/false);
  }
  for (const Entity entity : order) {
    project(entity, deduped[entity], /*withDescendants=*/true);
  }
  return firstDiagnostic;
}

/// Takes the diagnostic that a hook of the document reports while the tree changes. The hook sees
/// only the new value. The place of the attribute is known when the whole edit is made.
class ModelHookDiagnostic {
public:
  explicit ModelHookDiagnostic(Registry& registry) : registry_(registry) {
    (void)take();
    auto* mutations = registry.ctx().find<donner::components::TreeMutationContext>();
    if (mutations == nullptr || !mutations->modelHooks.applyAttribute) {
      return;
    }
    applyAttribute_ = std::move(mutations->modelHooks.applyAttribute);
    mutations->modelHooks.applyAttribute = [this](EntityHandle element,
                                                  const xml::XMLQualifiedNameRef& name,
                                                  bool removed, bool markSettledTransformPaint) {
      const bool hadDiagnostic = hasDiagnostic();
      applyAttribute_(element, name, removed, markSettledTransformPaint);
      if (!hadDiagnostic && hasDiagnostic()) {
        element_ = element.entity();
        attribute_ = xml::XMLQualifiedName(name);
      }
    };
  }

  ~ModelHookDiagnostic() {
    if (auto* mutations = registry_.ctx().find<donner::components::TreeMutationContext>();
        mutations != nullptr && applyAttribute_) {
      mutations->modelHooks.applyAttribute = std::move(applyAttribute_);
    }
  }

  ModelHookDiagnostic(const ModelHookDiagnostic&) = delete;
  ModelHookDiagnostic(ModelHookDiagnostic&&) = delete;
  ModelHookDiagnostic& operator=(const ModelHookDiagnostic&) = delete;
  ModelHookDiagnostic& operator=(ModelHookDiagnostic&&) = delete;

  /// Report the diagnostic at its attribute in the accepted text, unless there is one already.
  void reportTo(const SourceViewImpl& impl, SourceEditResult& outResult) {
    std::optional<ParseDiagnostic> diagnostic = take();
    if (!diagnostic.has_value() || outResult.diagnostic.has_value()) {
      return;
    }
    if (registry_.valid(element_)) {
      std::optional<SourceRange> range = impl.attributeRange(element_, attribute_);
      if (!range.has_value()) {
        range = impl.nodeRange(element_);
      }
      diagnostic->range = range.value_or(diagnostic->range);
    }
    outResult.diagnostic = std::move(diagnostic);
  }

private:
  bool hasDiagnostic() const {
    const auto* context = registry_.ctx().find<components::SVGDocumentContext>();
    return context != nullptr && context->lastModelHookDiagnostic.has_value();
  }

  std::optional<ParseDiagnostic> take() {
    auto* context = registry_.ctx().find<components::SVGDocumentContext>();
    return context != nullptr ? std::exchange(context->lastModelHookDiagnostic, std::nullopt)
                              : std::nullopt;
  }

  Registry& registry_;
  std::function<void(EntityHandle, const xml::XMLQualifiedNameRef&, bool, bool)> applyAttribute_;
  Entity element_ = entt::null;
  xml::XMLQualifiedName attribute_ = xml::XMLQualifiedName("");
};

/// Move the diagnostic of an accepted edit from the accepted text to its place in the pane.
void MoveDiagnosticToPane(const SourceDraftList& drafts, SourceEditResult& result) {
  if (!result.diagnostic.has_value() || !result.diagnostic->range.start.offset.has_value()) {
    return;
  }
  SourceRange& range = result.diagnostic->range;
  const std::size_t start = *range.start.offset;
  const std::size_t paneStart = drafts.documentToPaneOffset(start);
  const std::size_t length = std::max(range.end.offset.value_or(start), start) - start;
  range = SourceRange{FileOffset::Offset(paneStart), FileOffset::Offset(paneStart + length)};
}

void StoreUpdatedLengths(Registry& reg, const PendingCommitState& state) {
  for (const auto& [entity, lengths] : state.lengthUpdates) {
    if (!reg.valid(entity)) {
      continue;
    }
    InvalidateChildByteBlocks(reg, entity);
    SourceNodeLengths updated = lengths;
    if (const auto* existing = reg.try_get<SourceNodeLengths>(entity)) {
      updated.isBlockHead = existing->isBlockHead;
    }
    reg.emplace_or_replace<SourceNodeLengths>(entity, updated);
  }
}

void ApplyRunLengthUpdates(Registry& reg, const SiblingRun& run, const PendingCommitState& state,
                           const std::optional<std::size_t>& dirtyBlockMin,
                           const std::optional<std::size_t>& dirtyBlockMax) {
  StoreUpdatedLengths(reg, state);
  if (dirtyBlockMin.has_value() && dirtyBlockMax.has_value()) {
    RechunkDirtyChildBlocks(reg, run.parent, *dirtyBlockMin, *dirtyBlockMax);
  } else {
    InvalidateChildByteBlocks(reg, run.parent);
  }
}

/// Free the removed nodes that nothing refers to. An edit uses the nodes that it removed until its
/// end, so they are not freed with the change that removes them.
void FreeDeferredNodesIfConfigured(Registry& reg) {
  if (auto* mutCtx = reg.ctx().find<donner::components::TreeMutationContext>();
      mutCtx != nullptr && mutCtx->freeRemovedNodes) {
    mutCtx->freeRemovedNodes();
  }
}

bool HasCompleteLocation(const xml::XMLNode& node) {
  const std::optional<SourceRange> loc = node.getNodeLocation();
  return loc.has_value() && loc->start.offset.has_value() && loc->end.offset.has_value();
}

bool ParsedRunHasUnlocatedElement(const xml::XMLNode& parsedRunRoot, const SiblingRun& run) {
  std::vector<xml::XMLNode> stack{parsedRunRoot};
  while (!stack.empty()) {
    const xml::XMLNode cur = stack.back();
    stack.pop_back();
    for (std::optional<xml::XMLNode> child = cur.firstChild(); child.has_value();
         child = child->nextSibling()) {
      if (child->type() == xml::XMLNode::Type::Data || ParseKeepIndex(*child, run).has_value()) {
        continue;
      }
      if (!HasCompleteLocation(*child)) {
        return true;
      }
      if (child->type() == xml::XMLNode::Type::Element) {
        stack.push_back(*child);
      }
    }
  }
  return false;
}

std::optional<std::string_view> ParentAcceptedSlice(const SourceViewImpl& impl, Entity parent) {
  const std::optional<SourceRange> parentRange =
      ComputeNodeRange(impl.registry(), impl.rootEntity(), parent, impl.prologBytes);
  if (!parentRange.has_value() || !parentRange->start.offset.has_value() ||
      !parentRange->end.offset.has_value()) {
    return std::nullopt;
  }
  const std::size_t start = *parentRange->start.offset;
  const std::size_t end = *parentRange->end.offset;
  if (end < start || end > impl.sourceText.size()) {
    return std::nullopt;
  }
  return std::string_view(impl.sourceText).substr(start, end - start);
}

bool UpdatedEntitiesHaveValidChildSums(const Registry& reg, const PendingCommitState& state) {
  for (const auto& [entity, _] : state.lengthUpdates) {
    if (!reg.valid(entity) || !reg.all_of<SourceNodeLengths>(entity)) {
      continue;
    }
    if (!VerifyDirectChildLengthSum(reg, entity)) {
      return false;
    }
  }
  return true;
}

bool HasXmlChild(const Registry& reg, Entity entity) {
  Entity child = reg.get<TreeComponent>(entity).firstChild();
  while (child != entt::null && !IsXmlSourceEntity(reg, child)) {
    child = reg.get<TreeComponent>(child).nextSibling();
  }
  return child != entt::null;
}

/// Whether \p entity has bytes in its content but no node for them.
bool HasContentWithoutNode(const Registry& reg, Entity entity) {
  const auto* lengths = reg.valid(entity) ? reg.try_get<SourceNodeLengths>(entity) : nullptr;
  return lengths != nullptr && !lengths->fromEntityExpansion && lengths->contentBytes() > 0 &&
         !HasXmlChild(reg, entity);
}

/// Whether an element that \p run changes needs a text without characters. The parser makes no node
/// for a reference to an empty entity. Without one, a new child would get the wrong place.
bool NeedsEmptyText(const SourceViewImpl& impl, const SiblingRun& run,
                    const PendingCommitState& state) {
  const Registry& reg = impl.registry();
  return impl.hasDoctypeOrEntities &&
         (HasContentWithoutNode(reg, run.parent) ||
          std::ranges::any_of(state.lengthUpdates, [&](const auto& update) {
            return HasContentWithoutNode(reg, update.first);
          }));
}

/// Whether the lengths that \p state stored for the nodes in \p run are complete and fit together.
bool HasCompleteLengths(const SourceViewImpl& impl, const SiblingRun& run,
                        const PendingCommitState& state) {
  const Registry& reg = impl.registry();
  return VerifyDirectChildLengthSum(reg, run.parent) &&
         UpdatedEntitiesHaveValidChildSums(reg, state) && !NeedsEmptyText(impl, run, state);
}

void FinalizeParentLengthsAfterRun(SourceViewImpl& impl, const SiblingRun& run,
                                   const PendingCommitState& state, bool hasUnlocatedElement) {
  Registry& reg = impl.registry();
  if (!hasUnlocatedElement && HasCompleteLengths(impl, run, state)) {
    if (impl.hasEntityExpandedElements) {
      impl.hasEntityExpandedElements = RegistryHasEntityExpandedNodes(reg, impl.rootEntity());
    }
    return;
  }
  const std::optional<std::string_view> slice = ParentAcceptedSlice(impl, run.parent);
  if (!slice.has_value()) {
    impl.lengthsValid = false;
    return;
  }
  bool subHasEntityExpanded = false;
  const bool ok = AssignSubtreeLengthsFromSource(reg, run.parent, *slice, &subHasEntityExpanded,
                                                 /*allowEntityExpanded=*/true);
  if (!ok || !VerifyDirectChildLengthSum(reg, run.parent)) {
    impl.lengthsValid = false;
    return;
  }
  if (subHasEntityExpanded || impl.hasEntityExpandedElements) {
    impl.hasEntityExpandedElements =
        subHasEntityExpanded || RegistryHasEntityExpandedNodes(reg, impl.rootEntity());
  }
}

bool HasXmlnsAttribute(const Registry& reg, Entity entity) {
  const auto* attrs = reg.valid(entity) ? reg.try_get<AttributesComponent>(entity) : nullptr;
  return attrs != nullptr && std::ranges::any_of(attrs->attributes(), IsNamespaceAttr);
}

bool RunChangesXmlnsAttribute(const PendingCommitState& state, const Registry& reg) {
  return std::ranges::any_of(
             state.toProject,
             [&](const auto& listed) { return HasXmlnsAttribute(reg, listed.first); }) ||
         std::ranges::any_of(state.changedParents,
                             [&](Entity entity) { return HasXmlnsAttribute(reg, entity); }) ||
         std::ranges::any_of(state.created,
                             [&](Entity entity) { return HasXmlnsAttribute(reg, entity); });
}

void UpdateLastAcceptedRetryScope(SourceViewImpl& impl, const SiblingRun& run,
                                  const PendingCommitState& state) {
  if (run.parent == impl.rootEntity() || RunChangesXmlnsAttribute(state, impl.registry())) {
    impl.lastAcceptedRetryScope = std::nullopt;
    return;
  }
  const std::optional<SourceRange> range =
      ComputeNodeRange(impl.registry(), impl.rootEntity(), run.parent, impl.prologBytes);
  if (range.has_value() && range->start.offset.has_value() && range->end.offset.has_value()) {
    impl.lastAcceptedRetryScope = std::make_pair(*range->start.offset, *range->end.offset);
  } else {
    impl.lastAcceptedRetryScope = std::nullopt;
  }
}

bool TryCommitParsedRun(SourceViewImpl& impl, const SiblingRun& run,
                        const xml::XMLNode& parsedRunRoot, std::size_t editDocStart,
                        std::size_t editDocEnd, std::size_t replacementSize,
                        bool insertBeforePointDraft, SourceEditResult& outResult) {
  const bool hasUnlocatedElement = ParsedRunHasUnlocatedElement(parsedRunRoot, run);
  FreeDeferredNodesIfConfigured(impl.registry());
  xml::XMLDocument dstDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  Registry& reg = impl.registry();
  std::optional<std::size_t> dirtyBlockMin;
  std::optional<std::size_t> dirtyBlockMax;
  if (reg.all_of<ChildByteBlocks>(run.parent) && run.firstIndex < run.lastIndex &&
      run.lastIndex <= run.children.size()) {
    dirtyBlockMin = FindChildBlockIndex(reg, run.parent, run.children[run.firstIndex]);
    dirtyBlockMax = FindChildBlockIndex(reg, run.parent, run.children[run.lastIndex - 1]);
  }
  PendingCommitState state;
  ModelHookDiagnostic hookDiagnostic(reg);
  {
    SuppressObserverGuard guard(impl);
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(dstDoc.registry());
    BuildRunDiff(dstDoc, parsedRunRoot, run, state);
    impl.nodesCompared += state.nodesCompared;
    if (Expected<void, TreeChangeError> ok = ExecuteChanges(dstDoc.registry(), state); !ok) {
      RecordDiagnosticFailure(ErrorInEdit(ok.error().error.message, ok.error().kind), outResult);
      return false;
    }
  }
  if (!state.changes.empty()) {
    ++impl.domMutationCount;
  }
  ApplyRunLengthUpdates(reg, run, state, dirtyBlockMin, dirtyBlockMax);
  std::vector<std::size_t> keptNewStarts;
  const std::string acceptedBytes = ReconstructAcceptedRunBytes(impl, run, &keptNewStarts);
  const std::size_t oldLen = run.docEnd - run.docStart;
  std::string oldText = impl.sourceText.substr(run.docStart, oldLen);
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(acceptedBytes.size()) - static_cast<std::ptrdiff_t>(oldLen);
  AddTotalBytesDelta(reg, impl.rootEntity(), run.parent, delta);
  impl.sourceText.replace(run.docStart, oldLen, acceptedBytes);
  FinalizeParentLengthsAfterRun(impl, run, state, hasUnlocatedElement);
  UpdateLastAcceptedRetryScope(impl, run, state);
  const std::size_t runPaneStart = impl.drafts.documentToPaneOffset(run.docStart);
  impl.appendPendingByteDelta(SourceByteDelta{.start = run.docStart,
                                              .paneStart = runPaneStart,
                                              .oldLength = oldLen,
                                              .newText = acceptedBytes,
                                              .oldText = std::move(oldText)});
  EraseDraftsOutsideKept(impl.drafts, run);
  EraseActiveFoldedDrafts(impl);
  ShiftDraftsForAcceptedRun(impl.drafts, run, keptNewStarts, acceptedBytes.size(), editDocStart,
                            editDocEnd, replacementSize, insertBeforePointDraft);
  ++impl.sourceVersion;

  const xml::XMLSourceDelta sourceDelta{
      .offset = editDocStart,
      .removedLength = editDocEnd - editDocStart,
      .insertedLength = replacementSize,
  };
  const std::span<const xml::XMLSourceDelta> deltaSpan(&sourceDelta, 1);
  {
    SuppressObserverGuard guard(impl);
    outResult.diagnostic = ProjectPendingElements(impl, state, deltaSpan);
  }
  hookDiagnostic.reportTo(impl, outResult);
  MoveDiagnosticToPane(impl.drafts, outResult);
  outResult.accepted = true;
  outResult.keptAsDraft = false;
  outResult.limitExceeded = false;
  outResult.sourceVersion = impl.sourceVersion;
  return true;
}

std::optional<xml::XMLNode> UniqueWrapperElement(const xml::XMLNode& root,
                                                 std::string_view expectedTag) {
  std::optional<xml::XMLNode> found;
  for (std::optional<xml::XMLNode> child = root.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::Element) {
      continue;
    }
    if (found.has_value() || child->tagName().toString() != expectedTag) {
      return std::nullopt;
    }
    found = child;
  }
  return found;
}

bool ValidateWrapperBounds(const xml::XMLNode& wrapper, std::size_t expectedStart,
                           std::size_t expectedEnd) {
  const std::optional<SourceRange> loc = wrapper.getNodeLocation();
  return loc.has_value() && loc->start.offset.has_value() && loc->end.offset.has_value() &&
         *loc->start.offset == expectedStart && *loc->end.offset == expectedEnd;
}

/// Where the text that starts at \p docStart of the accepted text starts in the pane.
///
/// @param folded Ranges of the drafts that the edit takes over. Their text is not in the pane.
/// @param hasDraftsAtStart Whether the text starts with the drafts at \p docStart.
std::size_t PaneStartOf(const SourceDraftList& drafts,
                        std::span<const std::pair<std::size_t, std::size_t>> folded,
                        std::size_t docStart, bool hasDraftsAtStart) {
  std::size_t inserted = 0;
  std::size_t removed = 0;
  for (const SourceDraft& draft : drafts.entries()) {
    const bool isInFront =
        draft.start < docStart ? draft.end <= docStart : draft.end == docStart && !hasDraftsAtStart;
    if (isInFront && std::ranges::find(folded, std::pair(draft.start, draft.end)) == folded.end()) {
      inserted += draft.text.size();
      removed += draft.end - draft.start;
    }
  }
  return docStart + inserted - removed;
}

/// Move \p diagnostic from a text that was read alone to the pane.
///
/// @param prefixBytes Bytes in front of the part that is in the pane.
/// @param paneStart Start of this part in the pane.
ParseDiagnostic MovePartToPane(ParseDiagnostic diagnostic, std::size_t prefixBytes,
                               std::size_t paneStart) {
  for (FileOffset* position : {&diagnostic.range.start, &diagnostic.range.end}) {
    if (position->offset.has_value()) {
      const std::size_t offset = std::max(*position->offset, prefixBytes) - prefixBytes;
      *position = FileOffset::Offset(paneStart + offset);
    }
  }
  return diagnostic;
}

/// Let \p diagnostic point to the \p size bytes at \p paneStart if it has no position.
ParseDiagnostic PlaceInPane(ParseDiagnostic diagnostic, std::size_t paneStart, std::size_t size) {
  if (!diagnostic.range.start.offset.has_value()) {
    diagnostic.range =
        SourceRange{FileOffset::Offset(paneStart), FileOffset::Offset(paneStart + size)};
  }
  return diagnostic;
}

std::size_t MapWrappedOffsetToPane(const SourceViewImpl& impl, const SiblingRun& run,
                                   std::size_t wrappedOffset) {
  const std::size_t basePane = PaneStartOf(impl.drafts, impl.activeFoldedDrafts, run.docStart,
                                           /*hasDraftsAtStart=*/run.docStart == run.docEnd);
  if (wrappedOffset <= run.wrappedPrefix.size()) {
    return basePane;
  }
  std::ptrdiff_t paneOffset =
      static_cast<std::ptrdiff_t>(basePane + (wrappedOffset - run.wrappedPrefix.size()));
  for (const KeptPlaceholder& kept : run.kept) {
    if (kept.wrappedEnd <= wrappedOffset) {
      // INVARIANT: Only the children behind a run can have drafts. An element in a run that has
      // one is not a placeholder.
      const std::size_t paneLength = kept.behindRun
                                         ? impl.drafts.documentToPaneOffset(kept.docEnd) -
                                               impl.drafts.documentToPaneOffset(kept.docStart)
                                         : kept.docEnd - kept.docStart;
      paneOffset += static_cast<std::ptrdiff_t>(paneLength) -
                    static_cast<std::ptrdiff_t>(kept.wrappedEnd - kept.wrappedStart);
    }
  }
  return paneOffset > 0 ? static_cast<std::size_t>(paneOffset) : 0;
}

ParseDiagnostic MapWrappedDiagnostic(const SourceViewImpl& impl, const SiblingRun& run,
                                     ParseDiagnostic diag) {
  if (diag.range.start.offset.has_value()) {
    diag.range.start =
        FileOffset::Offset(MapWrappedOffsetToPane(impl, run, *diag.range.start.offset));
  }
  if (diag.range.end.offset.has_value()) {
    diag.range.end = FileOffset::Offset(MapWrappedOffsetToPane(impl, run, *diag.range.end.offset));
  }
  return diag;
}

/// Whether \p error is inside of a placeholder of \p run or at the end of the text. This is where a
/// value without a closing quote fails, because it goes over the next tag.
bool IsErrorOfTagInPlaceholder(const SiblingRun& run, const ParseDiagnostic& error) {
  if (run.kept.empty() || IsLimit(error.kind) || !error.range.start.offset.has_value()) {
    return false;
  }
  const std::size_t offset = *error.range.start.offset;
  return offset >= run.wrappedText.size() ||
         std::ranges::any_of(run.kept, [offset](const KeptPlaceholder& kept) {
           return offset > kept.wrappedStart && offset < kept.wrappedEnd;
         });
}

void ClearFailure(SourceEditResult& result) {
  result.diagnostic = std::nullopt;
  result.failureReason = SourceEditFailureReason::None;
  result.limitExceeded = false;
}

/// Whether every placeholder of \p run is a node below \p parsedRunRoot. One in a comment or a
/// CDATA section is only text.
bool AllKeptAreNodes(const xml::XMLNode& parsedRunRoot, const SiblingRun& run) {
  std::size_t found = 0;
  std::vector<xml::XMLNode> pending;
  if (!run.kept.empty()) {
    pending.push_back(parsedRunRoot);
  }
  while (!pending.empty()) {
    const xml::XMLNode node = pending.back();
    pending.pop_back();
    for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
         child = child->nextSibling()) {
      if (ParseKeepIndex(*child, run).has_value()) {
        ++found;
      } else {
        pending.push_back(*child);
      }
    }
  }
  return found == run.kept.size();
}

/// Options to parse the text of \p run. Each placeholder in it has an attribute that the document
/// does not have.
xml::XMLParser::Options BuildRunXmlOptions(const SourceViewImpl& impl, const SiblingRun& run) {
  xml::XMLParser::Options options = BuildFragmentXmlOptions(impl);
  // INVARIANT: The sum is smaller than the limit only if it does not fit. The limit stays then.
  options.maxTotalAttributes = std::max<std::uint64_t>(
      options.maxTotalAttributes, options.maxTotalAttributes + run.kept.size());
  return options;
}

/// Parse the text of \p run, unless the edit has read more than \p maxBytes then.
std::optional<xml::XMLDocument> ParseRunText(SourceViewImpl& impl, SiblingRun& run,
                                             std::size_t maxBytes, std::size_t& bytesParsedThisEdit,
                                             SourceEditResult& outResult) {
  if (bytesParsedThisEdit > 0 && bytesParsedThisEdit + run.wrappedText.size() > maxBytes) {
    outResult.failureReason = SourceEditFailureReason::IncrementalBudgetExhausted;
    outResult.diagnostic = ErrorInEdit("Incremental parse budget exceeded");
    return std::nullopt;
  }
  bytesParsedThisEdit += run.wrappedText.size();
  impl.bytesRead += run.wrappedText.size();
  xml::XMLParser::Options xmlOptions = BuildRunXmlOptions(impl, run);
  // INVARIANT: The wrapper is no element of the document. It has the namespace declarations of all
  // elements around the run, so the limit for one element does not hold for it.
  xmlOptions.maxTopLevelAttributes = xmlOptions.maxTotalAttributes;
  auto xmlParsed = xml::XMLParser::Parse(run.wrappedText, xmlOptions);
  if (xmlParsed.hasError()) {
    run.tagEndsInPlaceholder = IsErrorOfTagInPlaceholder(run, xmlParsed.error());
    RecordDiagnosticFailure(MapWrappedDiagnostic(impl, run, std::move(xmlParsed.error())),
                            outResult);
    return std::nullopt;
  }
  return std::move(xmlParsed.result());
}

/// Whether \p text, which was parsed into the content of \p root, has a document type declaration
/// in that content. It changes the meaning of all text behind it, so no part can be read alone.
bool HasDoctypeInContent(const xml::XMLNode& root, std::string_view text) {
  std::vector<xml::XMLNode> pending;
  if (MightMentionDoctype(text)) {
    pending.push_back(root);
  }
  while (!pending.empty()) {
    const xml::XMLNode node = pending.back();
    pending.pop_back();
    if (node.type() == xml::XMLNode::Type::DocType) {
      return true;
    }
    for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
         child = child->nextSibling()) {
      pending.push_back(*child);
    }
  }
  return false;
}

/// The element around the text of \p run in \p parsed, or `std::nullopt` with a diagnostic if the
/// text has an end tag for it or a document type declaration.
std::optional<xml::XMLNode> FindWrapperOfWholeRun(const SourceViewImpl& impl, const SiblingRun& run,
                                                  const xml::XMLDocument& parsed,
                                                  SourceEditResult& outResult) {
  std::optional<xml::XMLNode> wrapper = UniqueWrapperElement(parsed.root(), run.runTag);
  if (!wrapper.has_value() ||
      !ValidateWrapperBounds(*wrapper, impl.doctypeDeclaration.size(), run.wrappedText.size())) {
    outResult.diagnostic = ErrorInEdit("Unexpected wrapper structure in fragment edit",
                                       DiagnosticKind::UnclosedElement);
    return std::nullopt;
  }
  if (HasDoctypeInContent(*wrapper, run.runText)) {
    RequireWholeText(outResult);
    return std::nullopt;
  }
  return wrapper;
}

bool TryApplyAtParent(SourceViewImpl& impl, Entity parent, std::size_t runDocStart,
                      std::size_t runDocEnd, std::size_t editDocStart, std::size_t editDocEnd,
                      std::string_view replacement, bool insertBeforePointDraft,
                      std::size_t& bytesParsedThisEdit, SourceEditResult& outResult) {
  const std::size_t singleAttemptFloor = 16u * 1024u + replacement.size() * 2u;
  const std::size_t maxIncrementalParseBytes =
      std::max<std::size_t>(singleAttemptFloor, impl.sourceText.size() * 4u);
  std::optional<SiblingRun> run = BuildRunForParent(impl, parent, runDocStart, runDocEnd);
  const auto close =
      ComputeClosingTagRange(impl.registry(), impl.rootEntity(), parent, impl.prologBytes);
  if (!run.has_value() || !close.has_value()) {
    return false;
  }
  if (!ChildrenEndBefore(*run, *close->start.offset)) {
    outResult.diagnostic = ErrorInEdit("The stored source positions do not fit the source text");
    return false;
  }
  if (DraftCrossesOffset(impl.drafts, run->docStart) ||
      DraftCrossesOffset(impl.drafts, run->docEnd)) {
    outResult.diagnostic =
        ErrorInEdit("Unclosed draft crosses element boundary", DiagnosticKind::UnclosedElement);
    return false;
  }
  AssembleRunText(impl, *run, editDocStart, editDocEnd, replacement);
  std::optional<xml::XMLDocument> parsed =
      ParseRunText(impl, *run, maxIncrementalParseBytes, bytesParsedThisEdit, outResult);
  if (parsed.has_value() ? !AllKeptAreNodes(parsed->root(), *run) : run->tagEndsInPlaceholder) {
    run->keepsElements = false;
    ClearFailure(outResult);
    AssembleRunText(impl, *run, editDocStart, editDocEnd, replacement);
    parsed = ParseRunText(impl, *run, maxIncrementalParseBytes, bytesParsedThisEdit, outResult);
  }
  if (!parsed.has_value()) {
    return false;
  }
  const std::optional<xml::XMLNode> parsedRoot =
      FindWrapperOfWholeRun(impl, *run, *parsed, outResult);
  return parsedRoot.has_value() && CheckLimitsOfText(impl, *run, outResult) &&
         TryCommitParsedRun(impl, *run, *parsedRoot, editDocStart, editDocEnd, replacement.size(),
                            insertBeforePointDraft, outResult);
}

void FreeDeferredRemovedNodes(Registry& reg) {
  if (auto* mutCtx = reg.ctx().find<donner::components::TreeMutationContext>();
      mutCtx != nullptr && mutCtx->freeRemovedNodes) {
    mutCtx->freeRemovedNodes();
  }
}

void CommitSimpleSourceSlice(SourceViewImpl& impl, std::size_t sliceStart, std::size_t sliceEnd,
                             const std::string& replacement, std::size_t editDocStart,
                             std::size_t editDocEnd, std::size_t editReplacementSize,
                             bool insertBeforePointDraft, SourceEditResult& outResult) {
  FreeDeferredRemovedNodes(impl.registry());
  const std::size_t oldLen = sliceEnd - sliceStart;
  std::string oldText = impl.sourceText.substr(sliceStart, oldLen);
  impl.sourceText.replace(sliceStart, oldLen, replacement);
  const std::size_t slicePaneStart = impl.drafts.documentToPaneOffset(sliceStart);
  impl.appendPendingByteDelta(SourceByteDelta{.start = sliceStart,
                                              .paneStart = slicePaneStart,
                                              .oldLength = oldLen,
                                              .newText = replacement,
                                              .oldText = std::move(oldText)});
  impl.drafts.eraseWithin(sliceStart, sliceEnd);
  EraseActiveFoldedDrafts(impl);
  impl.drafts.shiftAfterDocumentEdit(sliceStart, oldLen, replacement.size(),
                                     insertBeforePointDraft);
  if (oldLen > 0) {
    ShiftLeadingPointDraftIfInsertedBefore(impl.drafts, sliceStart, editDocStart, editDocEnd,
                                           editReplacementSize, insertBeforePointDraft);
  }
  ++impl.domMutationCount;
  ++impl.sourceVersion;
  outResult.accepted = true;
  outResult.keptAsDraft = false;
  outResult.limitExceeded = false;
  outResult.sourceVersion = impl.sourceVersion;
}

bool IsTrackedPrologNode(xml::XMLNode::Type type) {
  return type == xml::XMLNode::Type::XMLDeclaration || type == xml::XMLNode::Type::Comment ||
         type == xml::XMLNode::Type::ProcessingInstruction || type == xml::XMLNode::Type::DocType;
}

bool IsTrackedEpilogNode(xml::XMLNode::Type type) {
  return type == xml::XMLNode::Type::Comment || type == xml::XMLNode::Type::ProcessingInstruction ||
         type == xml::XMLNode::Type::DocType;
}

bool SameOutsideRootNode(const xml::XMLNode& oldNode, const xml::XMLNode& newNode) {
  if (oldNode.type() != newNode.type()) {
    return false;
  }
  if (oldNode.type() == xml::XMLNode::Type::XMLDeclaration) {
    return SameElementAttributes(oldNode, newNode);
  }
  if (oldNode.type() == xml::XMLNode::Type::ProcessingInstruction) {
    return oldNode.tagName().name == newNode.tagName().name && oldNode.value() == newNode.value();
  }
  return oldNode.value() == newNode.value();
}

std::vector<xml::XMLNode> CollectPrologNodes(const xml::XMLNode& root, Entity stopEntity,
                                             bool stopAtAnyElement) {
  std::vector<xml::XMLNode> nodes;
  for (auto child = root.firstChild(); child.has_value(); child = child->nextSibling()) {
    if ((stopEntity != entt::null && child->entityHandle().entity() == stopEntity) ||
        (stopAtAnyElement && child->type() == xml::XMLNode::Type::Element)) {
      break;
    }
    if (IsTrackedPrologNode(child->type())) {
      nodes.push_back(*child);
    }
  }
  return nodes;
}

/// Add the changes from \p oldNodes to \p newNodes, which are all in front of the root element or
/// all behind it, to \p state.
///
/// @param reference Node behind the new nodes, or an empty handle.
/// @return Whether there is a change.
bool DiffNodesOutsideRoot(xml::XMLDocument& dstDoc, std::span<const xml::XMLNode> oldNodes,
                          std::span<const xml::XMLNode> newNodes, EntityHandle reference,
                          PendingCommitState& state) {
  if (std::ranges::equal(oldNodes, newNodes, SameOutsideRootNode)) {
    return false;
  }
  const EntityHandle documentNode = dstDoc.root().entityHandle();
  std::vector<xml::XMLNode> doctypes;
  for (const xml::XMLNode& oldNode : oldNodes) {
    if (oldNode.type() == xml::XMLNode::Type::DocType) {
      doctypes.push_back(oldNode);
    }
    state.changes.push_back(TreeChange::RemoveNode(documentNode, oldNode.entityHandle()));
  }
  std::size_t nextDoctype = 0;
  for (const xml::XMLNode& newNode : newNodes) {
    const bool sameDoctype = newNode.type() == xml::XMLNode::Type::DocType &&
                             nextDoctype < doctypes.size() &&
                             doctypes[nextDoctype].value() == newNode.value();
    const Entity node = sameDoctype ? doctypes[nextDoctype++].entityHandle().entity()
                                    : CreateNodeOfType(dstDoc, newNode, state);
    state.changes.push_back(
        TreeChange::InsertNode(documentNode, EntityHandle(dstDoc.registry(), node), reference));
  }
  return true;
}

/// Add the changes from the nodes in front of the root element to those of \p parsed to \p state.
void DiffPrologNodes(const SourceViewImpl& impl, xml::XMLDocument& dstDoc,
                     const xml::XMLDocument& parsed, PendingCommitState& state) {
  const std::vector<xml::XMLNode> oldNodes =
      CollectPrologNodes(dstDoc.root(), impl.rootEntity(), false);
  const std::vector<xml::XMLNode> newNodes = CollectPrologNodes(parsed.root(), entt::null, true);
  if (!DiffNodesOutsideRoot(dstDoc, oldNodes, newNodes,
                            EntityHandle(dstDoc.registry(), impl.rootEntity()), state)) {
    return;
  }
  const auto isInstruction = [](const xml::XMLNode& node) {
    return node.type() == xml::XMLNode::Type::ProcessingInstruction;
  };
  state.changesPrologInstructions =
      std::ranges::any_of(oldNodes, isInstruction) || std::ranges::any_of(newNodes, isInstruction);
}

/// The comments, instructions and document type declarations behind \p root.
std::vector<xml::XMLNode> CollectEpilogNodes(const xml::XMLNode& root) {
  std::vector<xml::XMLNode> nodes;
  for (std::optional<xml::XMLNode> node = root.nextSibling(); node; node = node->nextSibling()) {
    if (IsTrackedEpilogNode(node->type())) {
      nodes.push_back(*node);
    }
  }
  return nodes;
}

/// Add the changes from the nodes behind the root element to those behind \p parsedRoot to
/// \p state.
void DiffEpilogNodes(const SourceViewImpl& impl, xml::XMLDocument& dstDoc,
                     const xml::XMLNode& parsedRoot, PendingCommitState& state) {
  const std::optional<xml::XMLNode> root =
      xml::XMLNode::TryCast(EntityHandle(dstDoc.registry(), impl.rootEntity()));
  if (root.has_value()) {
    (void)DiffNodesOutsideRoot(dstDoc, CollectEpilogNodes(*root), CollectEpilogNodes(parsedRoot),
                               EntityHandle(), state);
  }
}

void UpdatePrologStylesheets(SourceViewImpl& impl, const PendingCommitState& state) {
  if (state.changesPrologInstructions) {
    SuppressObserverGuard guard(impl);
    [[maybe_unused]] DocumentWriteAccess access = impl.document.writeAccess();
    internal::SyncPrologXmlStylesheets(impl.document);
  }
}

/// Make the changes in \p state, which are all outside of the root element. If they are refused,
/// \p outResult has the reason.
bool ChangeNodesOutsideRoot(SourceViewImpl& impl, PendingCommitState& state,
                            SourceEditResult& outResult) {
  if (state.changes.empty()) {
    return true;
  }
  {
    SuppressObserverGuard guard(impl);
    if (Expected<void, TreeChangeError> ok = ExecuteChanges(impl.registry(), state); !ok) {
      RecordDiagnosticFailure(ErrorInEdit(ok.error().error.message, ok.error().kind), outResult);
      return false;
    }
  }
  UpdatePrologStylesheets(impl, state);
  ++impl.domMutationCount;
  return true;
}

/// As \ref ChangeNodesOutsideRoot, for the nodes in front of the root element in \p parsed.
bool ChangeProlog(SourceViewImpl& impl, const xml::XMLDocument& parsed,
                  SourceEditResult& outResult) {
  xml::XMLDocument dstDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  PendingCommitState state;
  DiffPrologNodes(impl, dstDoc, parsed, state);
  return ChangeNodesOutsideRoot(impl, state, outResult);
}

/// As \ref ChangeNodesOutsideRoot, for the nodes behind \p parsedRoot.
bool ChangeEpilog(SourceViewImpl& impl, const xml::XMLNode& parsedRoot,
                  SourceEditResult& outResult) {
  xml::XMLDocument dstDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  PendingCommitState state;
  DiffEpilogNodes(impl, dstDoc, parsedRoot, state);
  return ChangeNodesOutsideRoot(impl, state, outResult);
}

bool HasOnlyValidPrologNodes(const xml::XMLNode& docRoot, std::string_view probeTag) {
  bool sawProbe = false;
  for (std::optional<xml::XMLNode> child = docRoot.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (sawProbe) {
      return false;
    }
    const xml::XMLNode::Type type = child->type();
    if (type == xml::XMLNode::Type::Element) {
      if (child->tagName().toString() != probeTag || child->firstChild().has_value()) {
        return false;
      }
      sawProbe = true;
    } else if (type == xml::XMLNode::Type::Data) {
      const std::optional<RcString> value = child->value();
      if (value.has_value() &&
          std::string_view(*value).find_first_not_of(" \t\r\n") != std::string_view::npos) {
        return false;
      }
    }
  }
  return sawProbe;
}

bool TryApplyPrologEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                        std::string_view replacement, bool insertBeforePointDraft,
                        SourceEditResult& outResult) {
  if (docEnd > impl.prologBytes || DraftCrossesOffset(impl.drafts, impl.prologBytes)) {
    return false;
  }
  bool editApplied = false;
  const std::string candidateProlog = SpliceSliceWithDraftsAndEdit(
      impl, 0, impl.prologBytes, docStart, docEnd, replacement, editApplied);
  const std::string probeTag = ChooseAbsentTag(kRunTag, candidateProlog);
  const std::string probe = candidateProlog + "<" + probeTag + "/>";
  impl.bytesRead += probe.size();
  auto xmlParsed = xml::XMLParser::Parse(probe, BuildFragmentXmlOptions(impl));
  if (xmlParsed.hasError()) {
    RecordDiagnosticFailure(xmlParsed.error(), outResult);
    return false;
  }
  if (!HasOnlyValidPrologNodes(xmlParsed.result().root(), probeTag)) {
    outResult.diagnostic = ErrorInEdit("Unexpected content before root element");
    return false;
  }
  if (ExtractParsedDoctypeDeclarations(xmlParsed.result().registry(), probe) !=
      impl.doctypeDeclaration) {
    RequireWholeText(outResult);
    return false;
  }
  if (!CheckRoomInAcceptedText(impl, impl.prologBytes, candidateProlog.size(), outResult) ||
      !ChangeProlog(impl, xmlParsed.result(), outResult)) {
    return false;
  }
  CopyDoctypeContext(xmlParsed.result().registry(), impl.registry());
  const std::size_t oldProlog = impl.prologBytes;
  impl.prologBytes = candidateProlog.size();
  CommitSimpleSourceSlice(impl, 0, oldProlog, candidateProlog, docStart, docEnd, replacement.size(),
                          insertBeforePointDraft, outResult);
  return true;
}

bool HasOnlyValidEpilogSiblings(const xml::XMLNode& parsedRoot) {
  for (std::optional<xml::XMLNode> sibling = parsedRoot.nextSibling(); sibling.has_value();
       sibling = sibling->nextSibling()) {
    const xml::XMLNode::Type type = sibling->type();
    if (type == xml::XMLNode::Type::Comment || type == xml::XMLNode::Type::ProcessingInstruction) {
      continue;
    }
    if (type == xml::XMLNode::Type::Data) {
      const std::optional<RcString> value = sibling->value();
      if (!value.has_value() ||
          std::string_view(*value).find_first_not_of(" \t\r\n") == std::string_view::npos) {
        continue;
      }
    }
    return false;
  }
  return true;
}

bool TryApplyEpilogEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                        std::string_view replacement, bool insertBeforePointDraft,
                        SourceEditResult& outResult) {
  const std::size_t rootEnd = impl.sourceText.size() - impl.epilogBytes;
  if (docStart < rootEnd || DraftCrossesOffset(impl.drafts, rootEnd)) {
    return false;
  }
  bool editApplied = false;
  const std::string candidateEpilog = SpliceSliceWithDraftsAndEdit(
      impl, rootEnd, impl.sourceText.size(), docStart, docEnd, replacement, editApplied);
  const std::string probeTag = ChooseAbsentTag(kRunTag, candidateEpilog);
  const std::string probe = "<" + probeTag + "/>" + candidateEpilog;
  impl.bytesRead += probe.size();
  auto xmlParsed = xml::XMLParser::Parse(probe, BuildFragmentXmlOptions(impl));
  if (xmlParsed.hasError()) {
    const std::size_t paneStart =
        PaneStartOf(impl.drafts, impl.activeFoldedDrafts, rootEnd,
                    /*hasDraftsAtStart=*/rootEnd == impl.sourceText.size());
    RecordDiagnosticFailure(
        MovePartToPane(xmlParsed.error(), probe.size() - candidateEpilog.size(), paneStart),
        outResult);
    return false;
  }
  const std::optional<xml::XMLNode> parsedProbe = xmlParsed.result().root().firstChild();
  if (!parsedProbe.has_value() || parsedProbe->type() != xml::XMLNode::Type::Element ||
      parsedProbe->tagName().toString() != probeTag || parsedProbe->firstChild().has_value() ||
      !HasOnlyValidEpilogSiblings(*parsedProbe)) {
    outResult.diagnostic = ErrorInEdit("Unexpected content after root element");
    return false;
  }
  if (!CheckRoomInAcceptedText(impl, impl.epilogBytes, candidateEpilog.size(), outResult) ||
      !ChangeEpilog(impl, *parsedProbe, outResult)) {
    return false;
  }
  const std::size_t oldEnd = impl.sourceText.size();
  impl.epilogBytes = candidateEpilog.size();
  CommitSimpleSourceSlice(impl, rootEnd, oldEnd, candidateEpilog, docStart, docEnd,
                          replacement.size(), insertBeforePointDraft, outResult);
  return true;
}

std::optional<std::size_t> ValidateClosingTagProbe(const xml::XMLDocument& doc,
                                                   std::string_view rootTag, std::size_t maxBytes) {
  const std::optional<xml::XMLNode> parsedRoot = UniqueWrapperElement(doc.root(), rootTag);
  if (!parsedRoot.has_value() || parsedRoot->firstChild().has_value() ||
      !HasOnlyValidEpilogSiblings(*parsedRoot)) {
    return std::nullopt;
  }
  const std::size_t newCloseBytes = RangeByteLength(parsedRoot->getClosingTagLocation());
  return (newCloseBytes > 0 && newCloseBytes <= maxBytes) ? std::make_optional(newCloseBytes)
                                                          : std::nullopt;
}

bool TryApplyRootClosingEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                             std::string_view replacement, bool insertBeforePointDraft,
                             SourceEditResult& outResult) {
  const Registry& reg = impl.registry();
  const auto rootClose =
      ComputeClosingTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  if (!rootClose.has_value() || !rootClose->start.offset.has_value()) {
    return false;
  }
  const std::size_t closeStart = *rootClose->start.offset;
  if (docStart < closeStart || DraftCrossesOffset(impl.drafts, closeStart)) {
    return false;
  }
  bool editApplied = false;
  const std::string candidateTail = SpliceSliceWithDraftsAndEdit(
      impl, closeStart, impl.sourceText.size(), docStart, docEnd, replacement, editApplied);
  const std::string rootTag = reg.get<TreeComponent>(impl.rootEntity()).tagName().toString();
  const std::string probe = "<" + rootTag + ">" + candidateTail;
  impl.bytesRead += probe.size();
  auto xmlParsed = xml::XMLParser::Parse(probe, BuildFragmentXmlOptions(impl));
  if (xmlParsed.hasError()) {
    const std::size_t paneStart = PaneStartOf(impl.drafts, impl.activeFoldedDrafts, closeStart,
                                              /*hasDraftsAtStart=*/false);
    RecordDiagnosticFailure(
        MovePartToPane(xmlParsed.error(), probe.size() - candidateTail.size(), paneStart),
        outResult);
    return false;
  }
  const std::optional<std::size_t> newCloseBytes =
      ValidateClosingTagProbe(xmlParsed.result(), rootTag, candidateTail.size());
  if (!newCloseBytes.has_value() ||
      !CheckRoomInAcceptedText(impl, impl.sourceText.size() - closeStart, candidateTail.size(),
                               outResult)) {
    return false;
  }
  const std::optional<xml::XMLNode> parsedProbeRoot =
      UniqueWrapperElement(xmlParsed.result().root(), rootTag);
  if (parsedProbeRoot.has_value() && !ChangeEpilog(impl, *parsedProbeRoot, outResult)) {
    return false;
  }
  auto& lengths = impl.registry().get<SourceNodeLengths>(impl.rootEntity());
  const std::ptrdiff_t closeDelta = static_cast<std::ptrdiff_t>(*newCloseBytes) -
                                    static_cast<std::ptrdiff_t>(lengths.closingTagBytes);
  lengths.closingTagBytes = *newCloseBytes;
  lengths.totalBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(lengths.totalBytes) + closeDelta);
  const std::size_t oldEnd = impl.sourceText.size();
  impl.epilogBytes = candidateTail.size() - *newCloseBytes;
  CommitSimpleSourceSlice(impl, closeStart, oldEnd, candidateTail, docStart, docEnd,
                          replacement.size(), insertBeforePointDraft, outResult);
  return true;
}

/// The end of the content that an edit of the opening tag of the root element reads: the end of the
/// edit, or of a draft that starts in the tag.
std::size_t RootOpeningContentEnd(const SourceDraftList& drafts, std::size_t docEnd,
                                  std::size_t openEnd) {
  std::size_t contentEnd = std::max(docEnd, openEnd);
  for (const SourceDraft& draft : drafts.entries()) {
    if (draft.start < openEnd) {
      contentEnd = std::max(contentEnd, draft.end);
    }
  }
  return contentEnd;
}

/// The number of text nodes at the start of the content in \p run that become a part of the opening
/// tag or of new text, if the end of the tag moves. Zero if a draft starts in the text, because the
/// tag can be correct while the draft is not.
std::size_t CountLeadingText(const Registry& reg, const SourceDraftList& drafts,
                             const SiblingRun& run) {
  std::size_t count = 0;
  while (count < run.children.size() && IsDataNode(reg, run.children[count]) &&
         !IsEntityExpandedNode(reg, run.children[count])) {
    ++count;
  }
  const std::size_t textEnd = count > 0 ? run.childEnds[count - 1] : run.parentOpenEnd;
  const bool hasDraft = std::ranges::any_of(drafts.entries(), [&](const SourceDraft& draft) {
    return draft.start >= run.parentOpenEnd && draft.start < textEnd;
  });
  return hasDraft ? 0 : count;
}

/// If \p readsAllContent is false, only the children that the edit reaches and the text behind the
/// tag are read.
SiblingRun BuildRootOpeningRun(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                               std::string_view replacement, std::size_t openStart,
                               std::size_t openEnd, std::size_t closeStart, std::size_t closeEnd,
                               bool readsAllContent) {
  const Registry& reg = impl.registry();
  SiblingRun run;
  run.parent = impl.rootEntity();
  run.parentOpenEnd = openEnd;
  run.children = CollectChildren(reg, impl.rootEntity());
  run.childStarts.reserve(run.children.size());
  run.childEnds.reserve(run.children.size());
  run.firstIndex = 0;
  run.lastIndex = 0;
  const std::size_t contentEnd = RootOpeningContentEnd(impl.drafts, docEnd, openEnd);
  std::size_t cursor = openEnd;
  for (std::size_t i = 0; i < run.children.size(); ++i) {
    const auto* lengths = reg.try_get<SourceNodeLengths>(run.children[i]);
    const std::size_t childStart = cursor;
    const std::size_t childEnd = lengths != nullptr ? cursor + lengths->totalBytes : cursor;
    run.childStarts.push_back(childStart);
    run.childEnds.push_back(childEnd);
    if (lengths != nullptr && contentEnd > cursor) {
      run.lastIndex = i + 1;
    }
    cursor = childEnd;
  }
  if (run.lastIndex > 0) {
    ExtendRunOverAdjacentTextAndDrafts(reg, impl.drafts, run);
    run.firstIndex = 0;
  } else {
    run.lastIndex = CountLeadingText(reg, impl.drafts, run);
  }
  if (readsAllContent) {
    run.lastIndex = run.children.size();
  }
  run.docStart = openStart;
  run.docEnd = run.children.empty() ? closeStart : openEnd;
  if (run.lastIndex > 0) {
    if (const auto lastRange = ComputeNodeRange(
            reg, impl.rootEntity(), run.children[run.lastIndex - 1], impl.prologBytes)) {
      run.docEnd = *lastRange->end.offset;
    }
  }
  run.wrappedPrefix = impl.doctypeDeclaration;
  run.keepTag = ChooseAbsentTag(
      kKeepTag, std::string_view(impl.sourceText).substr(openStart, run.docEnd - openStart),
      replacement);
  bool editApplied = false;
  run.runText = SpliceSliceWithDraftsAndEdit(impl, run.docStart, run.docEnd, docStart, docEnd,
                                             replacement, editApplied);
  if (run.lastIndex < run.children.size()) {
    std::vector<Entity> trailing(run.children.begin() + static_cast<std::ptrdiff_t>(run.lastIndex),
                                 run.children.end());
    AppendKeptRangePlaceholder(run, std::move(trailing), run.docEnd, closeStart);
    run.kept.back().behindRun = true;
  }
  run.wrappedText =
      run.wrappedPrefix + run.runText + impl.sourceText.substr(closeStart, closeEnd - closeStart);
  return run;
}

/// Bring the lengths of the root element and its descendants up to date after \p run was committed.
void UpdateLengthsAfterRootRun(SourceViewImpl& impl, const SiblingRun& run,
                               const xml::XMLNode& parsedRoot, const PendingCommitState& state) {
  const std::optional<xml::XMLNode> firstChild = parsedRoot.firstChild();
  const bool childrenChanged =
      run.lastIndex > 0 || (firstChild.has_value() && !ParseKeepIndex(*firstChild, run));
  if (childrenChanged) {
    InvalidateChildByteBlocks(impl.registry(), run.parent);
  }
  FinalizeParentLengthsAfterRun(impl, run, state, ParsedRunHasUnlocatedElement(parsedRoot, run));
  if (childrenChanged && impl.lengthsValid) {
    EnsureChildByteBlocksForWideParent(impl.registry(), run.parent);
  }
}

bool CommitRootOpeningRun(SourceViewImpl& impl, const SiblingRun& run,
                          const xml::XMLNode& parsedRoot, std::size_t newOpenBytes,
                          std::size_t editDocStart, std::size_t editDocEnd,
                          std::size_t editReplacementSize, bool insertBeforePointDraft,
                          SourceEditResult& outResult) {
  FreeDeferredNodesIfConfigured(impl.registry());
  xml::XMLDocument dstDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  PendingCommitState state;
  ModelHookDiagnostic hookDiagnostic(impl.registry());
  {
    SuppressObserverGuard guard(impl);
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(dstDoc.registry());
    DiffAttributes(dstDoc.registry(), impl.rootEntity(), parsedRoot, state);
    BuildRunDiff(dstDoc, parsedRoot, run, state);
    impl.nodesCompared += state.nodesCompared;
    if (Expected<void, TreeChangeError> ok = ExecuteChanges(dstDoc.registry(), state); !ok) {
      RecordDiagnosticFailure(ErrorInEdit(ok.error().error.message, ok.error().kind), outResult);
      return false;
    }
  }
  if (!state.changes.empty()) {
    ++impl.domMutationCount;
  }
  Registry& mutReg = impl.registry();
  StoreUpdatedLengths(mutReg, state);
  const std::string acceptedBytes = ReconstructAcceptedRunBytes(impl, run, nullptr);
  const std::size_t keptTailBytes =
      run.kept.empty() ? 0 : (run.kept.back().docEnd - run.kept.back().docStart);
  const std::string acceptedSlice = acceptedBytes.substr(0, acceptedBytes.size() - keptTailBytes);
  const std::size_t oldLen = run.docEnd - run.docStart;
  std::string oldText = impl.sourceText.substr(run.docStart, oldLen);
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(acceptedSlice.size()) - static_cast<std::ptrdiff_t>(oldLen);
  auto& rootLengths = mutReg.get<SourceNodeLengths>(impl.rootEntity());
  rootLengths.openingTagBytes = newOpenBytes;
  rootLengths.totalBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(rootLengths.totalBytes) + delta);
  impl.sourceText.replace(run.docStart, oldLen, acceptedSlice);
  UpdateLengthsAfterRootRun(impl, run, parsedRoot, state);
  const std::size_t runPaneStart = impl.drafts.documentToPaneOffset(run.docStart);
  impl.appendPendingByteDelta(SourceByteDelta{.start = run.docStart,
                                              .paneStart = runPaneStart,
                                              .oldLength = oldLen,
                                              .newText = acceptedSlice,
                                              .oldText = std::move(oldText)});
  EraseDraftsOutsideKept(impl.drafts, run);
  EraseActiveFoldedDrafts(impl);
  impl.drafts.shiftAfterDocumentEdit(run.docStart, oldLen, acceptedSlice.size(),
                                     insertBeforePointDraft);
  if (oldLen > 0) {
    ShiftLeadingPointDraftIfInsertedBefore(impl.drafts, run.docStart, editDocStart, editDocEnd,
                                           editReplacementSize, insertBeforePointDraft);
  }
  ++impl.sourceVersion;
  {
    SuppressObserverGuard guard(impl);
    outResult.diagnostic = ProjectPendingElements(impl, state, {});
  }
  hookDiagnostic.reportTo(impl, outResult);
  MoveDiagnosticToPane(impl.drafts, outResult);
  outResult.accepted = true;
  outResult.keptAsDraft = false;
  outResult.limitExceeded = false;
  outResult.sourceVersion = impl.sourceVersion;
  return true;
}

bool IsRootOpeningEditSpan(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                           std::optional<SourceRange>& outOpen,
                           std::optional<SourceRange>& outClose) {
  const Registry& reg = impl.registry();
  const auto rootOpen =
      ComputeOpeningTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  const auto rootClose =
      ComputeClosingTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  if (!rootOpen.has_value() || !rootClose.has_value() || docStart < impl.prologBytes ||
      docStart >= *rootOpen->end.offset || docEnd > *rootClose->start.offset) {
    return false;
  }
  if (DraftCrossesOffset(impl.drafts, impl.prologBytes) ||
      DraftCrossesOffset(impl.drafts, *rootClose->start.offset)) {
    return false;
  }
  outOpen = rootOpen;
  outClose = rootClose;
  return true;
}

bool HasExpectedRootOpeningOffset(const xml::XMLNode& parsedRoot, std::size_t expectedStart,
                                  std::size_t newOpenBytes) {
  const std::optional<SourceRange> openLoc = parsedRoot.getOpeningTagLocation();
  return newOpenBytes > 0 && openLoc.has_value() && openLoc->start.offset == expectedStart;
}

/// Whether text behind \p run can complete the text in front of its placeholder: a tag that has no
/// end there, or a comment, CDATA section or instruction. An element cannot continue a tag.
bool CanContentCompleteRootRun(const Registry& reg, const SiblingRun& run,
                               const ParseDiagnostic& error) {
  if (run.kept.empty() || IsLimit(error.kind)) {
    return false;
  }
  const KeptPlaceholder& content = run.kept.back();
  return IsErrorOfTagInPlaceholder(run, error) || error.kind == DiagnosticKind::UnclosedSection ||
         (error.range.start.offset == content.wrappedStart &&
          IsDataNode(reg, content.entities.front()));
}

/// Read the opening tag of the root element with the edit. All of the content is read only if it
/// can complete the tag, and at most once.
std::optional<xml::XMLDocument> ParseRootOpeningRun(SourceViewImpl& impl, std::size_t docStart,
                                                    std::size_t docEnd,
                                                    std::string_view replacement,
                                                    const SourceRange& rootOpen,
                                                    const SourceRange& rootClose, SiblingRun& run,
                                                    SourceEditResult& outResult) {
  for (const bool readsAllContent : {false, true}) {
    run = BuildRootOpeningRun(impl, docStart, docEnd, replacement, *rootOpen.start.offset,
                              *rootOpen.end.offset, *rootClose.start.offset, *rootClose.end.offset,
                              readsAllContent);
    impl.bytesRead += run.wrappedText.size();
    auto xmlParsed = xml::XMLParser::Parse(run.wrappedText, BuildRunXmlOptions(impl, run));
    if (!xmlParsed.hasError()) {
      ClearFailure(outResult);
      return std::move(xmlParsed.result());
    }
    RecordDiagnosticFailure(MapWrappedDiagnostic(impl, run, xmlParsed.error()), outResult);
    if (!CanContentCompleteRootRun(impl.registry(), run, xmlParsed.error())) {
      break;
    }
  }
  return std::nullopt;
}

/// Whether \p parsedRoot is an `<svg>` element in the SVG namespace. Inline SVG needs no
/// declaration, so the namespace is added to \p parsedRoot, as the parser does for a new document.
bool IsSvgRoot(const SourceViewImpl& impl, xml::XMLNode& parsedRoot) {
  const xml::XMLQualifiedNameRef tag = parsedRoot.tagName();
  const std::optional<RcString> uri = parsedRoot.getNamespaceUri(tag.namespacePrefix);
  if (!uri.has_value() && impl.options.parseOptions.parseAsInlineSVG) {
    parsedRoot.setAttribute("xmlns", xml::components::kSvgNamespaceUri);
    return tag.name == "svg";
  }
  return tag.name == "svg" && uri == xml::components::kSvgNamespaceUri;
}

bool TryApplyRootOpeningEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                             std::string_view replacement, bool insertBeforePointDraft,
                             SourceEditResult& outResult) {
  std::optional<SourceRange> rootOpen;
  std::optional<SourceRange> rootClose;
  if (!IsRootOpeningEditSpan(impl, docStart, docEnd, rootOpen, rootClose)) {
    return false;
  }
  SiblingRun run;
  const std::optional<xml::XMLDocument> xmlParsed = ParseRootOpeningRun(
      impl, docStart, docEnd, replacement, *rootOpen, *rootClose, run, outResult);
  if (!xmlParsed.has_value()) {
    return false;
  }
  const std::string rootTag =
      impl.registry().get<TreeComponent>(impl.rootEntity()).tagName().toString();
  std::optional<xml::XMLNode> parsedRoot = UniqueWrapperElement(xmlParsed->root(), rootTag);
  const std::size_t newOpenBytes =
      parsedRoot.has_value() ? RangeByteLength(parsedRoot->getOpeningTagLocation()) : 0;
  if (!parsedRoot.has_value() || !HasOnlyValidEpilogSiblings(*parsedRoot) ||
      !HasExpectedRootOpeningOffset(*parsedRoot, impl.doctypeDeclaration.size(), newOpenBytes) ||
      HasDoctypeInContent(*parsedRoot, run.runText)) {
    RequireWholeText(outResult);
    return false;
  }
  if (!IsSvgRoot(impl, *parsedRoot)) {
    outResult.diagnostic = ErrorInEdit("Root element must be in the SVG namespace");
    return false;
  }
  return CheckLimitsOfText(impl, run, outResult) &&
         CommitRootOpeningRun(impl, run, *parsedRoot, newOpenBytes, docStart, docEnd,
                              replacement.size(), insertBeforePointDraft, outResult);
}

bool TryApplyRootOrOutsideEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                               std::string_view replacement, bool insertBeforePointDraft,
                               SourceEditResult& outResult) {
  if (docEnd <= impl.prologBytes) {
    return TryApplyPrologEdit(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                              outResult);
  }
  const std::size_t rootEnd = impl.sourceText.size() - impl.epilogBytes;
  const Registry& reg = impl.registry();
  const auto rootClose =
      ComputeClosingTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  if (docStart >= rootEnd) {
    if (rootClose.has_value() && rootClose->start.offset.has_value() &&
        impl.drafts.overlaps(*rootClose->start.offset, rootEnd)) {
      return TryApplyRootClosingEdit(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                                     outResult);
    }
    return TryApplyEpilogEdit(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                              outResult);
  }
  if (rootClose.has_value() && rootClose->start.offset.has_value() &&
      docStart >= *rootClose->start.offset) {
    return TryApplyRootClosingEdit(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                                   outResult);
  }
  return TryApplyRootOpeningEdit(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                                 outResult);
}

bool TouchesRootTagOrOutside(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                             std::string_view replacement) {
  if (docStart < impl.prologBytes || docEnd > (impl.sourceText.size() - impl.epilogBytes) ||
      (impl.drafts.overlaps(0, impl.prologBytes) && ContainsEntityReference(replacement))) {
    return true;
  }
  const Registry& reg = impl.registry();
  const auto rootOpen =
      ComputeOpeningTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  const auto rootClose =
      ComputeClosingTagRange(reg, impl.rootEntity(), impl.rootEntity(), impl.prologBytes);
  if (!rootOpen.has_value() || !rootClose.has_value()) {
    return true;
  }
  return docStart < *rootOpen->end.offset || docEnd > *rootClose->start.offset;
}

bool TryApplyWithParentDrafts(SourceViewImpl& impl, Entity parent, std::size_t docStart,
                              std::size_t docEnd, std::string_view replacement,
                              bool insertBeforePointDraft, std::size_t& bytesParsedThisEdit,
                              SourceEditResult& outResult) {
  if (impl.drafts.empty()) {
    return false;
  }
  const Registry& reg = impl.registry();
  const auto open = ComputeOpeningTagRange(reg, impl.rootEntity(), parent, impl.prologBytes);
  const auto close = ComputeClosingTagRange(reg, impl.rootEntity(), parent, impl.prologBytes);
  if (!open.has_value() || !close.has_value()) {
    return false;
  }
  std::size_t mergedStart = docStart;
  std::size_t mergedEnd = docEnd;
  bool expanded = false;
  for (const SourceDraft& draft : impl.drafts.entries()) {
    if (draft.start >= *open->end.offset && draft.end <= *close->start.offset) {
      mergedStart = std::min(mergedStart, draft.start);
      mergedEnd = std::max(mergedEnd, draft.end);
      expanded = true;
    }
  }
  if (!expanded || (mergedStart == docStart && mergedEnd == docEnd)) {
    return false;
  }
  return TryApplyAtParent(impl, parent, mergedStart, mergedEnd, docStart, docEnd, replacement,
                          insertBeforePointDraft, bytesParsedThisEdit, outResult);
}

/// Whether text around the part that \p result is about can complete it.
bool CanEscalateAfterFailure(const SourceEditResult& result) {
  return !result.limitExceeded && result.diagnostic.has_value() &&
         (result.diagnostic->kind == DiagnosticKind::UnclosedSection ||
          result.diagnostic->kind == DiagnosticKind::UnclosedElement);
}

bool TryApplyEditAtParentOrDrafts(SourceViewImpl& impl, Entity parent, std::size_t docStart,
                                  std::size_t docEnd, std::string_view replacement,
                                  bool insertBeforePointDraft, std::size_t& bytesParsedThisEdit,
                                  SourceEditResult& outResult) {
  if (TryApplyAtParent(impl, parent, docStart, docEnd, docStart, docEnd, replacement,
                       insertBeforePointDraft, bytesParsedThisEdit, outResult)) {
    return true;
  }
  if (outResult.refused || outResult.limitExceeded) {
    return false;
  }
  SourceEditResult withDrafts = outResult;
  const bool applied =
      TryApplyWithParentDrafts(impl, parent, docStart, docEnd, replacement, insertBeforePointDraft,
                               bytesParsedThisEdit, withDrafts);
  // INVARIANT: The other drafts can be what is not valid, so the edit keeps its own error. Only
  // well-formed text can wait for room.
  if (applied || DraftStateAfter(withDrafts.failureReason) == SourceDraftState::WaitsForRoom) {
    outResult = std::move(withDrafts);
  }
  return applied;
}

bool ApplyEditAcrossParents(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                            std::string_view replacement, bool insertBeforePointDraft,
                            SourceEditResult& outResult) {
  Entity parent = FindDeepestParentForRange(impl, docStart, docEnd);
  std::size_t bytesParsedThisEdit = 0;
  while (parent != entt::null) {
    if (TryApplyEditAtParentOrDrafts(impl, parent, docStart, docEnd, replacement,
                                     insertBeforePointDraft, bytesParsedThisEdit, outResult)) {
      return true;
    }
    if (HasNoVerdictOnText(outResult.failureReason) || !CanEscalateAfterFailure(outResult) ||
        parent == impl.rootEntity()) {
      break;
    }
    parent = impl.registry().get<TreeComponent>(parent).parent();
  }
  return false;
}

/// Whether the lengths of the source, the root element, and the elements around the given range add
/// up. Then all positions that an edit of the range needs are right.
bool LengthsAddUpAt(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd) {
  const Registry& reg = impl.registry();
  const Entity root = impl.rootEntity();
  if (!impl.hasLengthsInsideSource() ||
      impl.prologBytes + reg.get<SourceNodeLengths>(root).totalBytes + impl.epilogBytes !=
          impl.sourceText.size()) {
    return false;
  }
  Entity parent = FindDeepestParentForRange(impl, docStart, docEnd);
  while (parent != root && VerifyDirectChildLengthSum(reg, parent)) {
    parent = reg.get<TreeComponent>(parent).parent();
  }
  return parent == root && VerifyDirectChildLengthSum(reg, root);
}

/// Apply an edit by reading only the text around it. If that is not enough to tell whether the text
/// is valid, the reason in \p outResult is \ref SourceEditFailureReason::NeedsWholeText.
bool ApplyResolvedEditCore(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                           std::string_view replacement, bool insertBeforePointDraft,
                           SourceEditResult& outResult) {
  if (HasMisplacedDoctype(impl)) {
    RequireWholeText(outResult);
    return false;
  }
  // INVARIANT: An edit never uses positions outside of the text. Wrong lengths are read again from
  // the accepted text. If there are none for the nodes, only the whole text can repair the nodes.
  if (!LengthsAddUpAt(impl, docStart, docEnd) && !impl.initializeLengthsFromSource()) {
    RequireWholeText(outResult);
    return false;
  }
  const bool applied = TouchesRootTagOrOutside(impl, docStart, docEnd, replacement)
                           ? TryApplyRootOrOutsideEdit(impl, docStart, docEnd, replacement,
                                                       insertBeforePointDraft, outResult)
                           : ApplyEditAcrossParents(impl, docStart, docEnd, replacement,
                                                    insertBeforePointDraft, outResult);
  if (!applied && !outResult.diagnostic.has_value()) {
    RequireWholeText(outResult);
  }
  return applied;
}

bool TryApplyDisjointWithShift(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                               std::string_view replacement, std::size_t shiftOffset,
                               std::size_t shiftOldLen, std::size_t shiftNewLen,
                               bool insertBeforePointDraft, SourceEditResult& outResult) {
  SourceDraftList savedDrafts = std::move(impl.drafts);
  impl.drafts.clear();
  const std::size_t prevDeltasSize = impl.pendingByteDeltas.size();
  SourceEditResult retryResult;
  retryResult.sourceVersion = impl.sourceVersion;
  const bool applied = ApplyResolvedEditCore(impl, docStart, docEnd, replacement,
                                             /*insertBeforePointDraft=*/false, retryResult);
  if (applied) {
    for (std::size_t i = prevDeltasSize; i < impl.pendingByteDeltas.size(); ++i) {
      SourceByteDelta& delta = impl.pendingByteDeltas[i];
      delta.paneStart = savedDrafts.documentToPaneOffset(delta.start);
    }
    savedDrafts.shiftAfterDocumentEdit(shiftOffset, shiftOldLen, shiftNewLen,
                                       insertBeforePointDraft);
    impl.drafts = std::move(savedDrafts);
    outResult = std::move(retryResult);
    MoveDiagnosticToPane(impl.drafts, outResult);
    return true;
  }
  impl.drafts = std::move(savedDrafts);
  return false;
}

bool TryApplyDisjointFromDrafts(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                                std::string_view replacement, bool insertBeforePointDraft,
                                SourceEditResult& outResult) {
  return TryApplyDisjointWithShift(impl, docStart, docEnd, replacement, docStart, docEnd - docStart,
                                   replacement.size(), insertBeforePointDraft, outResult);
}

/// Whether an edit of the given range changes text of a draft. An insertion next to an inserted
/// draft does not.
bool DraftStrictlyOverlapsEdit(const SourceViewImpl& impl, std::size_t docStart,
                               std::size_t docEnd) {
  return std::ranges::any_of(impl.drafts.entries(), [&](const SourceDraft& draft) {
    const bool bothInsert = docStart == docEnd && draft.start == draft.end;
    return !bothInsert && draft.overlapsRange(docStart, docEnd);
  });
}

/// Apply an edit that failed next to the drafts, with the result \p outResult, as if there were
/// none. The text around it includes drafts that touch it, and those can be what is not valid.
bool ApplyWithoutDrafts(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                        std::string_view replacement, bool insertBeforePointDraft,
                        SourceEditResult& outResult) {
  // INVARIANT: An edit that takes over a draft contains the text of that draft. All drafts stay in
  // the list here, so the pane would show the text twice.
  if (!impl.activeFoldedDrafts.empty()) {
    return false;
  }
  const bool prologDraftBlocksEntity =
      impl.drafts.overlaps(0, impl.prologBytes) && ContainsEntityReference(replacement);
  return !outResult.refused && !outResult.limitExceeded && !impl.drafts.empty() &&
         !prologDraftBlocksEntity && !DraftStrictlyOverlapsEdit(impl, docStart, docEnd) &&
         TryApplyDisjointFromDrafts(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                                    outResult);
}

bool ApplyResolvedEdit(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                       std::string_view replacement, bool insertBeforePointDraft,
                       SourceEditResult& outResult) {
  return ApplyResolvedEditCore(impl, docStart, docEnd, replacement, insertBeforePointDraft,
                               outResult) ||
         ApplyWithoutDrafts(impl, docStart, docEnd, replacement, insertBeforePointDraft, outResult);
}

/// The options for a read of the whole pane text: those of a part, and the limits of the document.
xml::XMLParser::Options BuildWholeTextXmlOptions(const SourceViewImpl& impl) {
  xml::XMLParser::Options options = BuildFragmentXmlOptions(impl);
  if (const auto* context = impl.registry().ctx().find<xml::components::XMLDocumentContext>()) {
    options.maxElements =
        std::min<std::uint64_t>(options.maxElements, context->maximumSourceEditTreeNodes);
    options.maxNestingDepth =
        std::min(options.maxNestingDepth, context->maximumSourceEditTreeDepth);
  }
  return options;
}

/// Why a new document cannot have \p element at its root, in the words of the SVG parser.
///
/// @param isSecond Whether there is a root element in front of it.
ParseDiagnostic DescribeWrongRoot(const xml::XMLNode& element, bool isSecond) {
  const xml::XMLQualifiedNameRef name = element.tagName();
  const std::string tag = "<" + element.tagName().toString() + ">";
  std::string reason;
  if (isSecond || name.name != "svg") {
    reason = "Unexpected element " + tag + " at root, first element must be <svg>";
  } else {
    const std::optional<RcString> uri = element.getNamespaceUri(name.namespacePrefix);
    reason = tag + " has an " +
             (uri.has_value() ? "unexpected namespace URI '" + uri->str() + "'. "
                              : std::string("empty namespace URI. ")) +
             "Expected '" + std::string(xml::components::kSvgNamespaceUri) + "'";
  }
  const FileOffset start = element.sourceStartOffset().value_or(FileOffset::Offset(0));
  return ParseDiagnostic::Error(RcString(reason), SourceRange{start, start});
}

/// The root element of \p parsed, or `std::nullopt` with a diagnostic if a document cannot have
/// this text.
std::optional<xml::XMLNode> FindRootOfWholeText(const SourceViewImpl& impl,
                                                const xml::XMLDocument& parsed,
                                                SourceEditResult& outResult) {
  std::optional<xml::XMLNode> root;
  for (std::optional<xml::XMLNode> child = parsed.root().firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::Element) {
      continue;
    }
    if (root.has_value() || !IsSvgRoot(impl, *child)) {
      RecordDiagnosticFailure(DescribeWrongRoot(*child, root.has_value()), outResult);
      return std::nullopt;
    }
    root = child;
  }
  if (!root.has_value()) {
    RecordDiagnosticFailure(
        ParseDiagnostic::Error("No SVG element found in document",
                               SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)}),
        outResult);
  }
  return root;
}

/// Give the root element the tag name \p newName, which differs in the prefix only. Both names
/// stand for `<svg>` in the SVG namespace, see \ref IsSvgRoot.
void ChangeRootPrefix(SourceViewImpl& impl, const xml::XMLQualifiedNameRef& newName,
                      PendingCommitState& state) {
  Registry& reg = impl.registry();
  const Entity root = impl.rootEntity();
  if (xml::XMLQualifiedNameRef(reg.get<TreeComponent>(root).tagName()) == newName) {
    return;
  }
  reg.get<TreeComponent>(root).setTagName(newName);
  state.toProject.push_back({root, false});
  // INVARIANT: Without this state nothing has been drawn yet, and the first drawing computes all
  // styles.
  if (auto* renderState = reg.ctx().find<components::RenderTreeState>()) {
    renderState->needsFullRebuild = true;
    renderState->requestFullStyleRecompute();
  }
}

/// Change the document to \p parsed with the root element \p parsedRoot, read from the whole text.
/// Every value is compared, so that a new value of an entity reaches all of its references.
bool ChangeTreeToWholeText(SourceViewImpl& impl, const xml::XMLDocument& parsed,
                           const xml::XMLNode& parsedRoot, PendingCommitState& state,
                           SourceEditResult& outResult) {
  FreeDeferredNodesIfConfigured(impl.registry());
  xml::XMLDocument dstDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  Registry& reg = dstDoc.registry();
  SiblingRun run;
  run.parent = impl.rootEntity();
  run.children = CollectChildren(reg, run.parent);
  run.lastIndex = run.children.size();
  SuppressObserverGuard guard(impl);
  components::ScopedSuppressProjectedContentRefresh suppressRefresh(reg);
  // INVARIANT: The prefix changes before the attributes, because each change of a namespace
  // declaration looks up the namespace of the root element.
  const xml::XMLQualifiedName oldName = reg.get<TreeComponent>(run.parent).tagName();
  // INVARIANT: All changes are in one group. A node that goes outside of the root element makes
  // room for one in it, and the other way around.
  DiffPrologNodes(impl, dstDoc, parsed, state);
  DiffEpilogNodes(impl, dstDoc, parsedRoot, state);
  ChangeRootPrefix(impl, parsedRoot.tagName(), state);
  DiffAttributes(reg, run.parent, parsedRoot, state);
  BuildRunDiff(dstDoc, parsedRoot, run, state);
  impl.nodesCompared += state.nodesCompared;
  if (Expected<void, TreeChangeError> ok = ExecuteChanges(reg, state); !ok) {
    RecordDiagnosticFailure(
        ParseDiagnostic::Error(ok.error().error.message,
                               SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)},
                               ok.error().kind),
        outResult);
    reg.get<TreeComponent>(run.parent).setTagName(oldName);
    return false;
  }
  return true;
}

/// The changes of the accepted text that accept every draft. Each one starts where the ones before
/// it have moved it, so it has the same place in the accepted text and in the pane text.
std::vector<SourceByteDelta> DeltasOfAllDrafts(const SourceViewImpl& impl) {
  std::vector<SourceByteDelta> deltas;
  std::size_t inserted = 0;
  std::size_t removed = 0;
  for (const SourceDraft& draft : impl.drafts.entries()) {
    const std::size_t start = draft.start + inserted - removed;
    const std::size_t oldLength = draft.end - draft.start;
    deltas.push_back(SourceByteDelta{.start = start,
                                     .paneStart = start,
                                     .oldLength = oldLength,
                                     .newText = draft.text,
                                     .oldText = impl.sourceText.substr(draft.start, oldLength)});
    inserted += draft.text.size();
    removed += oldLength;
  }
  return deltas;
}

/// Take \p text, the whole pane text, as the accepted text after the tree was changed to it.
void StoreWholeText(SourceViewImpl& impl, xml::XMLDocument& parsed, const PendingCommitState& state,
                    std::string text) {
  Registry& reg = impl.registry();
  StoreUpdatedLengths(reg, state);
  CopyDoctypeContext(parsed.registry(), reg);
  UpdatePrologStylesheets(impl, state);
  impl.sourceText = std::move(text);
  impl.updateDoctypeDeclaration();
  impl.drafts.clear();
  impl.hasDeferredDraftRetry = false;
  impl.lastAcceptedRetryScope = std::nullopt;
  (void)impl.initializeLengthsFromSource();
  ++impl.sourceVersion;
  ++impl.domMutationCount;
}

/// Bring the parsed values of the changed elements up to date after \ref StoreWholeText.
void ProjectWholeText(SourceViewImpl& impl, const PendingCommitState& state,
                      ModelHookDiagnostic& hookDiagnostic, SourceEditResult& outResult) {
  {
    SuppressObserverGuard guard(impl);
    outResult.diagnostic = ProjectPendingElements(impl, state, {});
  }
  hookDiagnostic.reportTo(impl, outResult);
}

/// Read the whole pane text once, and if it is valid, accept every draft. The document stays the
/// same one, and so does every node that is still in the text.
bool TryAcceptAllDrafts(SourceViewImpl& impl, SourceEditResult& outResult) {
  std::string text = impl.drafts.buildPaneText(impl.sourceText);
  impl.bytesRead += text.size();
  auto parsed = xml::XMLParser::Parse(text, BuildWholeTextXmlOptions(impl));
  if (parsed.hasError()) {
    RecordDiagnosticFailure(parsed.error(), outResult);
    return false;
  }
  const std::optional<xml::XMLNode> parsedRoot =
      FindRootOfWholeText(impl, parsed.result(), outResult);
  PendingCommitState state;
  ModelHookDiagnostic hookDiagnostic(impl.registry());
  if (!parsedRoot.has_value() ||
      !ChangeTreeToWholeText(impl, parsed.result(), *parsedRoot, state, outResult)) {
    return false;
  }
  std::vector<SourceByteDelta> deltas = DeltasOfAllDrafts(impl);
  StoreWholeText(impl, parsed.result(), state, std::move(text));
  ProjectWholeText(impl, state, hookDiagnostic, outResult);
  for (SourceByteDelta& delta : deltas) {
    impl.appendPendingByteDelta(std::move(delta));
  }
  outResult.accepted = true;
  outResult.keptAsDraft = false;
  outResult.sourceVersion = impl.sourceVersion;
  return true;
}

/// As \ref TryAcceptAllDrafts. If the text is not valid, the error goes to the drafts that have no
/// error of their own, and to a single draft, because then the error is in that draft. If the text
/// is over a limit, at least one draft says so.
bool AcceptAllDraftsOrExplain(SourceViewImpl& impl, SourceEditResult& outResult) {
  impl.hasDeferredDraftRetry = false;
  if (TryAcceptAllDrafts(impl, outResult)) {
    return true;
  }
  if (!outResult.diagnostic.has_value()) {
    return false;
  }
  const auto explain = [&outResult](SourceDraft& draft) {
    draft.diagnostic = *outResult.diagnostic;
    draft.limitExceeded = outResult.limitExceeded;
  };
  std::vector<SourceDraft>& drafts = impl.drafts.mutableEntries();
  for (SourceDraft& draft : drafts) {
    if (draft.state != SourceDraftState::HasError || (drafts.size() == 1 && !draft.limitExceeded)) {
      explain(draft);
    }
  }
  if (outResult.limitExceeded && !impl.drafts.hasLimitError()) {
    explain(drafts.back());
  }
  return false;
}

/// Whether a draft contains a part of the pane text `[paneStart, paneEnd)`, or touches it if it is
/// empty.
bool HasDraftInPaneRange(const SourceDraftList& drafts, std::size_t paneStart,
                         std::size_t paneEnd) {
  std::size_t inserted = 0;
  std::size_t removed = 0;
  for (const SourceDraft& draft : drafts.entries()) {
    const std::size_t start = draft.start + inserted - removed;
    const std::size_t end = start + draft.text.size();
    if (paneStart == paneEnd ? (start <= paneStart && paneEnd <= end)
                             : (start < paneEnd && paneStart < end)) {
      return true;
    }
    inserted += draft.text.size();
    removed += draft.end - draft.start;
  }
  return false;
}

/// Try the drafts that had to wait after \p edit stayed a draft. A draft can also lose the error of
/// a limit then, because the edit can have removed what was over the limit.
void RetryWaitingDrafts(SourceViewImpl& impl, const SourceEdit& edit, SourceEditResult& result) {
  const bool isOtherOverLimit = !result.limitExceeded && impl.drafts.hasLimitError();
  if ((!impl.hasDeferredDraftRetry && !isOtherOverLimit) ||
      impl.retryDraftsImpl(/*readWholeText=*/false) == 0) {
    return;
  }
  if (!HasDraftInPaneRange(impl.drafts, edit.start, edit.start + edit.replacement.size())) {
    result = SourceEditResult{};
    result.accepted = true;
  }
  result.sourceVersion = impl.sourceVersion;
}

/// Read the whole pane text after an edit stayed a draft.
///
/// @param impl View.
/// @param edit Edit of the pane.
/// @param result Result of the edit, which can get accepted now.
void ReadWholeTextForDraft(SourceViewImpl& impl, const SourceEdit& edit, SourceEditResult& result) {
  if (result.keptAsDraft) {
    RetryWaitingDrafts(impl, edit, result);
  }
  if (!result.keptAsDraft) {
    return;
  }
  const bool hadLimitError = impl.drafts.hasLimitError();
  const bool explain = !result.limitExceeded && (HasNoVerdictOnText(result.failureReason) ||
                                                 impl.drafts.entries().size() == 1);
  SourceEditResult whole;
  if (AcceptAllDraftsOrExplain(impl, whole)) {
    result = std::move(whole);
  } else if ((explain || (whole.limitExceeded && !hadLimitError)) && whole.diagnostic.has_value()) {
    result.diagnostic = std::move(whole.diagnostic);
    result.failureReason = whole.failureReason;
    result.limitExceeded = whole.limitExceeded;
  }
}

/// Apply an edit of the accepted text, which has no drafts now, with a read of the whole text.
///
/// @param result Result of the attempt without that read.
bool ApplyWithWholeText(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                        std::string_view replacement, SourceEditResult& result) {
  if (result.refused || result.limitExceeded) {
    return false;
  }
  impl.drafts.insertOrMerge(
      impl.sourceText,
      SourceDraft{.start = docStart, .end = docEnd, .text = std::string(replacement)});
  SourceEditResult whole;
  whole.sourceVersion = impl.sourceVersion;
  const bool applied = TryAcceptAllDrafts(impl, whole);
  if (applied || whole.diagnostic.has_value()) {
    result = std::move(whole);
  }
  return applied;
}

}  // namespace

std::optional<ParseDiagnostic> SourceViewImpl::projectElementSubtree(
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas,
    bool withDescendants) {
  [[maybe_unused]] DocumentWriteAccess access = document.writeAccess();
  return internal::ProjectXMLSubtree(document, node, contentsReparsed, deltas, withDescendants);
}

bool DraftInRetryScope(const SourceViewImpl& impl, const SourceDraft& draft,
                       const std::optional<std::pair<std::size_t, std::size_t>>& docScope) {
  if (!docScope.has_value()) {
    return true;
  }
  if (draft.state == SourceDraftState::WaitsForRoom && !draft.limitExceeded) {
    return HasRoomInAcceptedText(impl, draft.end - draft.start, draft.text.size());
  }
  // INVARIANT: The limits count for the whole document, so a change anywhere can make room.
  return draft.limitExceeded || (draft.end >= docScope->first && draft.start <= docScope->second);
}

/// Give a draft its own error after another try, if it only had one because of a limit or of the
/// whole text.
void UpdateError(SourceViewImpl& impl, const SourceDraft& tried, const SourceEditResult& result) {
  if ((!tried.limitExceeded && tried.state == SourceDraftState::HasError) ||
      !result.diagnostic.has_value()) {
    return;
  }
  std::vector<SourceDraft>& drafts = impl.drafts.mutableEntries();
  const auto draft = std::ranges::find_if(drafts, [&tried](const SourceDraft& candidate) {
    return candidate.start == tried.start && candidate.end == tried.end;
  });
  if (draft == drafts.end()) {
    return;
  }
  draft->state = DraftStateAfter(result.failureReason);
  if (draft->state != SourceDraftState::HasError && !tried.limitExceeded) {
    return;
  }
  // INVARIANT: The limit can be one of all drafts together, which only the whole text shows.
  impl.hasDeferredDraftRetry |= tried.limitExceeded && !result.limitExceeded;
  const std::vector<std::pair<std::size_t, std::size_t>> range{{tried.start, tried.end}};
  const std::size_t paneStart =
      PaneStartOf(impl.drafts, range, tried.start, /*hasDraftsAtStart=*/false);
  draft->diagnostic = PlaceInPane(*result.diagnostic, paneStart, tried.text.size());
  draft->limitExceeded = result.limitExceeded;
}

/// Apply \p draft, which failed next to the other drafts with the result \p result, as if there
/// were no others.
bool ApplyWithoutOtherDrafts(SourceViewImpl& impl, const SourceDraft& draft,
                             SourceEditResult& result) {
  SourceDraftList drafts = impl.drafts;
  impl.drafts.eraseDraftExact(draft.start, draft.end);
  if (ApplyWithoutDrafts(impl, draft.start, draft.end, draft.text,
                         /*insertBeforePointDraft=*/false, result)) {
    return true;
  }
  impl.drafts = std::move(drafts);
  return false;
}

bool TryRetryOneDraft(SourceViewImpl& impl, const SourceDraft& draft) {
  impl.activeFoldedDrafts.clear();
  impl.activeFoldedDrafts.emplace_back(draft.start, draft.end);
  SourceEditResult result;
  const bool applied = ApplyResolvedEditCore(impl, draft.start, draft.end, draft.text,
                                             /*insertBeforePointDraft=*/false, result);
  impl.activeFoldedDrafts.clear();
  if (applied || ApplyWithoutOtherDrafts(impl, draft, result)) {
    return true;
  }
  UpdateError(impl, draft, result);
  return false;
}

bool RetryOneDraftPass(SourceViewImpl& impl, std::uint64_t startBytesRead,
                       std::uint64_t maxRetryBytes,
                       const std::optional<std::pair<std::size_t, std::size_t>>& docScope) {
  std::vector<SourceDraft> drafts = impl.drafts.entries();
  // INVARIANT: Drafts that cannot be accepted alone must not use up the bytes that the others need.
  // Those without room come behind those with room, and those with an error of their own come last.
  std::ranges::stable_sort(drafts, {}, [&impl](const SourceDraft& draft) {
    if (!draft.limitExceeded && draft.state == SourceDraftState::HasError) {
      return 2;
    }
    return HasRoomInAcceptedText(impl, draft.end - draft.start, draft.text.size()) ? 0 : 1;
  });
  return std::ranges::any_of(drafts, [&](const SourceDraft& draft) {
    return impl.bytesRead - startBytesRead < maxRetryBytes &&
           DraftInRetryScope(impl, draft, docScope) && TryRetryOneDraft(impl, draft);
  });
}

std::size_t SourceViewImpl::retryDraftsImpl(
    bool readWholeText, std::optional<std::pair<std::size_t, std::size_t>> docScope) {
  // INVARIANT: While the text of the pane is too large, no draft is tried, so that the user can
  // take back what was typed last.
  if (retryingDrafts || drafts.empty() || isPaneTooLarge()) {
    return 0;
  }
  retryingDrafts = true;
  const std::uint64_t startBytesRead = bytesRead;
  const std::uint64_t maxRetryBytes = std::min<std::uint64_t>(
      256u * 1024u,
      std::max<std::uint64_t>(4096u, static_cast<std::uint64_t>(sourceText.size()) * 2u));
  std::size_t totalAccepted = 0;
  while (!drafts.empty() && (bytesRead - startBytesRead) < maxRetryBytes &&
         RetryOneDraftPass(*this, startBytesRead, maxRetryBytes, docScope)) {
    ++totalAccepted;
  }
  if (readWholeText && !drafts.empty()) {
    const std::size_t remaining = drafts.entries().size();
    SourceEditResult result;
    totalAccepted += AcceptAllDraftsOrExplain(*this, result) ? remaining : 0;
  }
  retryingDrafts = false;
  return totalAccepted;
}

namespace {

bool EditTouchesRootCloseEnd(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd) {
  const auto rootClose = ComputeClosingTagRange(impl.registry(), impl.rootEntity(),
                                                impl.rootEntity(), impl.prologBytes);
  if (!rootClose.has_value() || !rootClose->start.offset.has_value() ||
      !rootClose->end.offset.has_value() || docEnd > *rootClose->end.offset) {
    return false;
  }
  return docStart >= *rootClose->start.offset || docEnd == *rootClose->end.offset;
}

bool ShouldTrimCommonSuffixForBoundaryEdit(const SourceViewImpl& impl, std::size_t docStart,
                                           std::size_t docEnd) {
  if (EditTouchesRootCloseEnd(impl, docStart, docEnd)) {
    return true;
  }
  return docStart <= impl.prologBytes && docEnd > impl.prologBytes;
}

/// How many bytes \p oldText, the text at \p docStart, and \p newText have in common at the start,
/// up to the closing tag of the root element. Zero if this is not more than the opening tag.
std::size_t CommonContentPrefix(const SourceViewImpl& impl, std::size_t docStart,
                                std::string_view oldText, std::string_view newText) {
  const Registry& reg = impl.registry();
  const Entity root = impl.rootEntity();
  const auto open = ComputeOpeningTagRange(reg, root, root, impl.prologBytes);
  const auto close = ComputeClosingTagRange(reg, root, root, impl.prologBytes);
  if (!open.has_value() || !close.has_value() || docStart > *close->start.offset) {
    return 0;
  }
  const std::string_view content = oldText.substr(0, *close->start.offset - docStart);
  const auto different =
      std::mismatch(content.begin(), content.end(), newText.begin(), newText.end()).first;
  const auto size = static_cast<std::size_t>(different - content.begin());
  return docStart + size >= *open->end.offset ? size : 0;
}

void TrimCommonEdgeBytesForRootEdit(const SourceViewImpl& impl,
                                    SourceDraftList::ResolvedPaneEdit& resolved) {
  if (!resolved.foldedDraftRanges.empty() ||
      !ShouldTrimCommonSuffixForBoundaryEdit(impl, resolved.docStart, resolved.docEnd)) {
    return;
  }
  const std::string_view oldSlice =
      std::string_view(impl.sourceText)
          .substr(resolved.docStart, resolved.docEnd - resolved.docStart);
  const std::string_view repView(resolved.replacement);
  std::size_t suffix = 0;
  while (suffix < oldSlice.size() && suffix < repView.size() &&
         oldSlice[oldSlice.size() - 1 - suffix] == repView[repView.size() - 1 - suffix]) {
    ++suffix;
  }
  const std::size_t shorter = std::min(oldSlice.size(), repView.size());
  std::size_t prefix = CommonContentPrefix(impl, resolved.docStart, oldSlice, repView);
  // INVARIANT: If the start and the end that both texts have in common overlap, the edit repeats a
  // part of the content or removes a repeated one. The first one stays, as if it were typed.
  if (prefix + suffix > shorter) {
    suffix = shorter - prefix;
  } else {
    prefix = 0;
  }
  resolved.docStart += prefix;
  resolved.docEnd -= suffix;
  resolved.replacement = std::string(repView.substr(prefix, repView.size() - prefix - suffix));
}

bool ValidateEditPreconditions(const SourceViewImpl& impl, const SourceEdit& edit,
                               std::size_t paneSize, SourceEditResult& result) {
  if (edit.expectedVersion.has_value() && *edit.expectedVersion != impl.sourceVersion) {
    result.refused = true;
    result.failureReason = SourceEditFailureReason::StaleVersion;
    result.diagnostic = ParseDiagnostic::Error(
        "Stale source version", SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)});
    return false;
  }
  if (edit.start > edit.end || edit.end > paneSize) {
    result.refused = true;
    result.failureReason = SourceEditFailureReason::InvalidRange;
    result.diagnostic = ParseDiagnostic::Error(
        "Source edit range is out of bounds",
        SourceRange{FileOffset::Offset(edit.start), FileOffset::Offset(edit.end)});
    return false;
  }
  return true;
}

void SetCleanResolvedEdit(std::size_t docCursor, std::size_t paneCursor, std::size_t paneStart,
                          std::size_t paneEnd, std::string_view replacement, bool beforePointDraft,
                          SourceDraftList::ResolvedPaneEdit& outResolved) {
  outResolved = SourceDraftList::ResolvedPaneEdit{
      .docStart = docCursor + (paneStart - paneCursor),
      .docEnd = docCursor + (paneEnd - paneCursor),
      .replacement = std::string(replacement),
      .insertBeforePointDraft = beforePointDraft,
  };
}

bool TryMatchDraftGap(const SourceDraft& draft, std::size_t docCursor, std::size_t paneCursor,
                      std::size_t cleanLen, std::size_t paneStart, std::size_t paneEnd,
                      std::string_view replacement,
                      SourceDraftList::ResolvedPaneEdit& outResolved) {
  if (paneStart < paneCursor || paneEnd > paneCursor + cleanLen) {
    return false;
  }
  const bool beforePointDraft = draft.start == draft.end && paneEnd == paneCursor + cleanLen;
  if (paneStart == paneEnd && !beforePointDraft) {
    return false;
  }
  SetCleanResolvedEdit(docCursor, paneCursor, paneStart, paneEnd, replacement, beforePointDraft,
                       outResolved);
  return true;
}

bool TryMatchTrailingCleanGap(std::size_t sourceSize, std::size_t docCursor, std::size_t paneCursor,
                              std::size_t paneStart, std::size_t paneEnd,
                              std::string_view replacement,
                              SourceDraftList::ResolvedPaneEdit& outResolved) {
  const std::size_t cleanLen = sourceSize > docCursor ? sourceSize - docCursor : 0;
  if (paneStart < paneEnd && paneStart >= paneCursor && paneEnd <= paneCursor + cleanLen) {
    SetCleanResolvedEdit(docCursor, paneCursor, paneStart, paneEnd, replacement, false,
                         outResolved);
    return true;
  }
  return false;
}

bool TryResolveCleanPaneEdit(const SourceViewImpl& impl, std::size_t paneStart, std::size_t paneEnd,
                             std::string_view replacement,
                             SourceDraftList::ResolvedPaneEdit& outResolved) {
  if (impl.drafts.empty()) {
    return false;
  }
  std::size_t paneCursor = 0;
  std::size_t docCursor = 0;
  for (const SourceDraft& draft : impl.drafts.entries()) {
    const std::size_t cleanLen = draft.start > docCursor ? draft.start - docCursor : 0;
    if (TryMatchDraftGap(draft, docCursor, paneCursor, cleanLen, paneStart, paneEnd, replacement,
                         outResolved)) {
      return true;
    }
    if (paneStart >= paneCursor && paneEnd <= paneCursor + cleanLen) {
      return false;
    }
    paneCursor += cleanLen + draft.text.size();
    docCursor = draft.end;
  }
  return TryMatchTrailingCleanGap(impl.sourceText.size(), docCursor, paneCursor, paneStart, paneEnd,
                                  replacement, outResolved);
}

/// Try the other drafts after an edit of the pane gave the text \p candidatePane and was accepted.
void FinalizeAcceptedPaneEdit(SourceViewImpl& impl, const SourceEdit& edit,
                              const std::string& candidatePane) {
  if (impl.sourceText == candidatePane) {
    impl.drafts.clear();
  }
  if (impl.drafts.empty()) {
    impl.hasDeferredDraftRetry = false;
  } else if (!edit.deferDraftRetry) {
    (void)impl.retryDraftsImpl(/*readWholeText=*/true, impl.hasDeferredDraftRetry
                                                           ? std::nullopt
                                                           : impl.lastAcceptedRetryScope);
  }
}

bool TryRestoreFoldedDraftToCleanSource(SourceViewImpl& impl,
                                        const SourceDraftList::ResolvedPaneEdit& resolved,
                                        const std::string& candidatePane, const SourceEdit& edit,
                                        SourceEditResult& result) {
  if (resolved.foldedDraftRanges.empty()) {
    return false;
  }
  const std::string_view oldSlice =
      std::string_view(impl.sourceText)
          .substr(resolved.docStart, resolved.docEnd - resolved.docStart);
  if (resolved.replacement != oldSlice) {
    return false;
  }
  for (const auto& [start, end] : resolved.foldedDraftRanges) {
    impl.drafts.eraseDraftExact(start, end);
  }
  impl.drafts.eraseWithin(resolved.docStart, resolved.docEnd);
  ++impl.sourceVersion;
  result.accepted = true;
  result.keptAsDraft = false;
  result.limitExceeded = false;
  result.sourceVersion = impl.sourceVersion;
  FinalizeAcceptedPaneEdit(impl, edit, candidatePane);
  return true;
}

bool TryApplyAdjacentCleanPaneEdit(SourceViewImpl& impl, const SourceEdit& edit,
                                   const SourceDraftList::ResolvedPaneEdit& folded,
                                   SourceEditResult& result) {
  if (result.refused || result.limitExceeded || folded.foldedDraftRanges.empty()) {
    return false;
  }
  if (impl.drafts.overlaps(0, impl.prologBytes) && ContainsEntityReference(edit.replacement)) {
    return false;
  }
  SourceDraftList::ResolvedPaneEdit rawResolved;
  if (!TryResolveCleanPaneEdit(impl, edit.start, edit.end, edit.replacement, rawResolved)) {
    return false;
  }
  const std::size_t shiftStart = rawResolved.docStart;
  const std::size_t shiftOldLen = rawResolved.docEnd - rawResolved.docStart;
  const std::size_t shiftNewLen = rawResolved.replacement.size();
  const bool insertBeforePointDraft = rawResolved.insertBeforePointDraft;
  TrimCommonEdgeBytesForRootEdit(impl, rawResolved);
  return TryApplyDisjointWithShift(impl, rawResolved.docStart, rawResolved.docEnd,
                                   rawResolved.replacement, shiftStart, shiftOldLen, shiftNewLen,
                                   insertBeforePointDraft, result);
}

bool ApplyOrFallbackCleanEdit(SourceViewImpl& impl, const SourceEdit& edit,
                              SourceDraftList::ResolvedPaneEdit& resolved,
                              SourceEditResult& result) {
  TrimCommonEdgeBytesForRootEdit(impl, resolved);
  impl.activeFoldedDrafts = resolved.foldedDraftRanges;
  bool applied = ApplyResolvedEdit(impl, resolved.docStart, resolved.docEnd, resolved.replacement,
                                   resolved.insertBeforePointDraft, result);
  impl.activeFoldedDrafts.clear();
  if (!applied) {
    applied = TryApplyAdjacentCleanPaneEdit(impl, edit, resolved, result);
  }
  return applied;
}

void ReconcilePaneMismatch(const SourceViewImpl& impl, const std::string& candidatePane) {
#ifndef NDEBUG
  assert(impl.drafts.buildPaneText(impl.sourceText) == candidatePane &&
         "SourceView pane text diverged from candidate pane");
#endif
  (void)impl;
  (void)candidatePane;
}

std::optional<DocumentWriteAccess> AcquireSourceViewWriteAccess(const SVGDocumentHandle& heldState,
                                                                SourceEditResult& result) {
  std::optional<DocumentWriteAccess> access = WriteAccessUnlessReading(*heldState);
  if (!access.has_value()) {
    result.refused = true;
    result.failureReason = SourceEditFailureReason::LockedByCurrentThreadReader;
    result.diagnostic = ParseDiagnostic::Error(
        RcString(kLockedForReading), SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)});
  }
  return access;
}

bool IsCleanNoOpEdit(const SourceViewImpl& impl, const SourceEdit& edit) {
  return impl.drafts.empty() && edit.end - edit.start == edit.replacement.size() &&
         std::string_view(impl.sourceText).substr(edit.start, edit.replacement.size()) ==
             edit.replacement;
}

void RecordEditAsDraft(SourceViewImpl& impl, const SourceDraftList::ResolvedPaneEdit& resolved,
                       SourceEditResult& result) {
  if (result.failureReason == SourceEditFailureReason::None) {
    result.failureReason = SourceEditFailureReason::ParseError;
  }
  ParseDiagnostic diagnostic =
      result.diagnostic.value_or(ErrorInEdit("Source edit could not be applied"));
  const std::size_t paneStart = PaneStartOf(
      impl.drafts, resolved.foldedDraftRanges, resolved.docStart,
      /*hasDraftsAtStart=*/resolved.foldedDraftRanges.empty() && resolved.insertBeforePointDraft);
  diagnostic = PlaceInPane(std::move(diagnostic), paneStart, resolved.replacement.size());
  RecordDraft(impl, resolved.docStart, resolved.docEnd, resolved.replacement,
              resolved.foldedDraftRanges, diagnostic, result.limitExceeded, result);
}

/// Record an edit with which the text of the pane is too large. The draft only waits for room, and
/// the error is that of the pane.
void RecordEditWithoutRoom(SourceViewImpl& impl, const SourceDraftList::ResolvedPaneEdit& resolved,
                           SourceEditResult& result) {
  WaitForRoom(result);
  RecordEditAsDraft(impl, resolved, result);
  RecordTooLarge(result);
}

void RecordDeferredRetryIfNeeded(SourceViewImpl& impl, const SourceEdit& edit) {
  if (!impl.drafts.empty() && (edit.deferDraftRetry || impl.isPaneTooLarge())) {
    impl.hasDeferredDraftRetry = true;
  }
}

void ApplyPreparedPaneEdit(SourceViewImpl& impl, const SourceEdit& edit,
                           SourceDraftList::ResolvedPaneEdit& resolved, std::size_t candidateSize,
                           SourceEditResult& result) {
  std::string lazyCandidatePane;
  auto ensureCandidatePane = [&]() -> const std::string& {
    if (lazyCandidatePane.empty()) {
      lazyCandidatePane =
          impl.drafts.empty() ? impl.sourceText : impl.drafts.buildPaneText(impl.sourceText);
      lazyCandidatePane.replace(edit.start, edit.end - edit.start, edit.replacement);
    }
    return lazyCandidatePane;
  };
#ifndef NDEBUG
  (void)ensureCandidatePane();
#endif
  if (candidateSize > impl.options.maximumSourceSize) {
    RecordEditWithoutRoom(impl, resolved, result);
  } else if (resolved.foldedDraftRanges.empty() ||
             !TryRestoreFoldedDraftToCleanSource(impl, resolved, ensureCandidatePane(), edit,
                                                 result)) {
    if (!impl.drafts.empty()) {
      (void)ensureCandidatePane();
    }
    if (ApplyOrFallbackCleanEdit(impl, edit, resolved, result)) {
      if (!impl.drafts.empty()) {
        FinalizeAcceptedPaneEdit(impl, edit, ensureCandidatePane());
      }
    } else if (result.refused) {
      return;
    } else {
      RecordEditAsDraft(impl, resolved, result);
      if (!edit.deferDraftRetry) {
        ReadWholeTextForDraft(impl, edit, result);
      }
    }
  }
  RecordDeferredRetryIfNeeded(impl, edit);
#ifndef NDEBUG
  ReconcilePaneMismatch(impl, ensureCandidatePane());
#endif
}

bool ValidateAcceptedDocumentEdit(const SourceViewImpl& impl, std::size_t docStart,
                                  std::size_t docEnd, std::string_view replacement,
                                  SourceEditResult& result) {
  if (docStart > docEnd || docEnd > impl.sourceText.size()) {
    result.refused = true;
    result.failureReason = SourceEditFailureReason::InvalidRange;
    result.diagnostic = ErrorInEdit("Document edit range is out of bounds");
    return false;
  }
  if (impl.drafts.overlaps(docStart, docEnd)) {
    result.refused = true;
    result.failureReason = SourceEditFailureReason::OverlapsDraft;
    result.diagnostic = ErrorInEdit("The text to change is part of text that is not valid");
    return false;
  }
  if (impl.exceedsSizeLimit(impl.sourceText.size() - (docEnd - docStart) + replacement.size(),
                            impl.drafts)) {
    result.refused = true;
    RecordTooLarge(result);
    return false;
  }
  return true;
}

/// Let the diagnostic of a refused edit of the accepted text point to the text that would change.
/// This text is still in the pane.
void PlaceErrorAtDocumentEdit(const SourceDraftList& drafts, std::size_t docStart,
                              std::size_t docEnd, SourceEditResult& result) {
  if (result.diagnostic.has_value()) {
    result.diagnostic->range =
        SourceRange{FileOffset::Offset(docStart), FileOffset::Offset(std::max(docStart, docEnd))};
    MoveDiagnosticToPane(drafts, result);
  }
}

/// Keeps the deltas that nobody has read yet, and drops those that are added in this scope. A new
/// delta can be joined to an old one, so the old ones have to be away.
class DropNewByteDeltas {
public:
  explicit DropNewByteDeltas(SourceViewImpl& impl)
      : impl_(impl),
        deltas_(std::exchange(impl.pendingByteDeltas, {})),
        bytes_(std::exchange(impl.pendingByteDeltasBytes, 0)),
        overflowed_(std::exchange(impl.pendingByteDeltasOverflowed, false)) {}

  DropNewByteDeltas(const DropNewByteDeltas&) = delete;
  DropNewByteDeltas& operator=(const DropNewByteDeltas&) = delete;

  ~DropNewByteDeltas() {
    impl_.pendingByteDeltas = std::move(deltas_);
    impl_.pendingByteDeltasBytes = bytes_;
    impl_.pendingByteDeltasOverflowed = overflowed_;
  }

private:
  SourceViewImpl& impl_;
  std::vector<SourceByteDelta> deltas_;
  std::size_t bytes_;
  bool overflowed_;
};

/// Apply an edit of the accepted text while \p impl has no drafts. No delta is recorded.
bool ApplyWithoutByteDelta(SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                           std::string_view replacement, SourceEditResult& result) {
  DropNewByteDeltas dropDeltas(impl);
  return ApplyResolvedEdit(impl, docStart, docEnd, replacement,
                           /*insertBeforePointDraft=*/false, result) ||
         ApplyWithWholeText(impl, docStart, docEnd, replacement, result);
}

bool IsAcceptedDocumentNoOp(const SourceViewImpl& impl, std::size_t docStart, std::size_t docEnd,
                            std::string_view replacement) {
  return docEnd - docStart == replacement.size() &&
         std::string_view(impl.sourceText).substr(docStart, replacement.size()) == replacement;
}

}  // namespace

SourceEditResult SourceView::applyEdit(const SourceEdit& edit) {
  SourceEditResult result;
  result.sourceVersion = impl_->sourceVersion;
  SVGDocumentHandle heldState = impl_->document.handle();
  std::optional<DocumentWriteAccess> access = AcquireSourceViewWriteAccess(heldState, result);
  if (!access.has_value()) {
    return result;
  }
  const std::uint64_t prevDomMutationCount = impl_->domMutationCount;
  DocumentMutationBatch batch(access->documentState(), /*commitOnScopeExit=*/true);
  struct CancelUnchangedBatch {
    DocumentMutationBatch& batch;
    const SourceViewImpl& impl;
    std::uint64_t prevCount;
    ~CancelUnchangedBatch() {
      if (impl.domMutationCount == prevCount) {
        batch.cancel();
      }
    }
  } cancelGuard{batch, *impl_, prevDomMutationCount};
  const std::size_t currentPaneSize = paneSize();
  if (!ValidateEditPreconditions(*impl_, edit, currentPaneSize, result)) {
    return result;
  }
  if (IsCleanNoOpEdit(*impl_, edit)) {
    result.accepted = true;
    return result;
  }
  const std::size_t candidateSize =
      currentPaneSize - (edit.end - edit.start) + edit.replacement.size();
  impl_->lastAcceptedRetryScope = std::nullopt;
  SourceDraftList::ResolvedPaneEdit resolved =
      impl_->drafts.resolvePaneEdit(impl_->sourceText, edit.start, edit.end, edit.replacement);
  impl_->drafts.shiftDiagnosticsAfterPaneEdit(edit.start, edit.end - edit.start,
                                              edit.replacement.size());
  ApplyPreparedPaneEdit(*impl_, edit, resolved, candidateSize, result);
  FreeDeferredNodesIfConfigured(impl_->registry());
  return result;
}

SourceEditResult SourceView::applyAcceptedDocumentEdit(std::size_t docStart, std::size_t docEnd,
                                                       std::string_view replacement) {
  SourceEditResult result;
  result.sourceVersion = impl_->sourceVersion;
  SVGDocumentHandle heldState = impl_->document.handle();
  std::optional<DocumentWriteAccess> access = AcquireSourceViewWriteAccess(heldState, result);
  if (!access.has_value()) {
    return result;
  }
  const std::uint64_t prevDomMutationCount = impl_->domMutationCount;
  DocumentMutationBatch batch(access->documentState(), /*commitOnScopeExit=*/true);
  struct CancelUnchangedBatch {
    DocumentMutationBatch& batch;
    const SourceViewImpl& impl;
    std::uint64_t prevCount;
    ~CancelUnchangedBatch() {
      if (impl.domMutationCount == prevCount) {
        batch.cancel();
      }
    }
  } cancelGuard{batch, *impl_, prevDomMutationCount};
  if (!ValidateAcceptedDocumentEdit(*impl_, docStart, docEnd, replacement, result)) {
    PlaceErrorAtDocumentEdit(impl_->drafts, docStart, docEnd, result);
    return result;
  }
  if (IsAcceptedDocumentNoOp(*impl_, docStart, docEnd, replacement)) {
    result.accepted = true;
    return result;
  }
  // INVARIANT: The edit changes the source text, and \p replacement can be a part of it.
  std::string newText(replacement);
  std::string oldSlice = impl_->sourceText.substr(docStart, docEnd - docStart);
  SourceDraftList savedDrafts = std::move(impl_->drafts);
  const bool hasDeferredDraftRetry = impl_->hasDeferredDraftRetry;
  impl_->drafts.clear();
  if (ApplyWithoutByteDelta(*impl_, docStart, docEnd, newText, result)) {
    const std::size_t paneStart = savedDrafts.documentToPaneOffset(docStart);
    savedDrafts.shiftAfterDocumentEdit(docStart, docEnd - docStart, newText.size());
    savedDrafts.shiftDiagnosticsAfterPaneEdit(paneStart, docEnd - docStart, newText.size());
    MoveDiagnosticToPane(savedDrafts, result);
    impl_->appendPendingByteDelta(SourceByteDelta{.start = docStart,
                                                  .paneStart = paneStart,
                                                  .oldLength = docEnd - docStart,
                                                  .newText = std::move(newText),
                                                  .oldText = std::move(oldSlice)});
  } else {
    result.accepted = false;
    result.keptAsDraft = false;
    PlaceErrorAtDocumentEdit(savedDrafts, docStart, docEnd, result);
  }
  impl_->drafts = std::move(savedDrafts);
  // INVARIANT: A read of the whole text forgets that drafts wait, but the saved ones still do. They
  // can also be valid now, such as those over a limit.
  impl_->hasDeferredDraftRetry = hasDeferredDraftRetry || result.accepted;
  FreeDeferredNodesIfConfigured(impl_->registry());
  return result;
}

std::size_t SourceView::retryDrafts() {
  SVGDocumentHandle heldState = impl_->document.handle();
  if (heldState->currentThreadHasReadAccess() && !heldState->currentThreadHasWriteAccess()) {
    return 0;
  }
  DocumentWriteAccess access = heldState->write();
  const std::uint64_t prevDomMutationCount = impl_->domMutationCount;
  DocumentMutationBatch batch(access.documentState(), /*commitOnScopeExit=*/true);
  const std::size_t applied = impl_->retryDraftsImpl(/*readWholeText=*/true);
  FreeDeferredNodesIfConfigured(impl_->registry());
  if (impl_->domMutationCount == prevDomMutationCount) {
    batch.cancel();
  }
  return applied;
}

}  // namespace donner::svg::source
