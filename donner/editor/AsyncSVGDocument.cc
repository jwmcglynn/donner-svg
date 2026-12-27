#include "donner/editor/AsyncSVGDocument.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/css/CSS.h"
#include "donner/css/Declaration.h"
#include "donner/editor/EditorParseOptions.h"
#include "donner/editor/LockState.h"
#include "donner/editor/ShapeClipboardCommands.h"
#include "donner/editor/TransformSyntaxPreserving.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGTextContentElement.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/internal/AnimationSchedule.h"
#include "donner/svg/internal/TransientTransform.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {

namespace {

constexpr std::size_t kMaxPublishedParseDiagnostics = 256;

svg::source::SourceView::Options EditorSourceViewOptions() {
  svg::source::SourceView::Options options;
  options.parseOptions = EditorParseOptions();
  options.maximumSourceSize = options.parseOptions.maximumInputSize;
  return options;
}

bool IsLimitDiagnosticReason(std::string_view reason) {
  return reason.find("limit") != std::string_view::npos ||
         reason.find("maximum") != std::string_view::npos ||
         reason.find("Maximum") != std::string_view::npos ||
         reason.find("exceeds") != std::string_view::npos ||
         reason.find("exceeded") != std::string_view::npos;
}

std::vector<xml::XMLSourceDelta> ConvertByteDeltas(
    const std::vector<svg::source::SourceByteDelta>& deltas) {
  std::vector<xml::XMLSourceDelta> out;
  out.reserve(deltas.size());
  for (const svg::source::SourceByteDelta& delta : deltas) {
    out.push_back(xml::XMLSourceDelta{
        .offset = delta.paneStart,
        .removedLength = delta.oldLength,
        .insertedLength = delta.newText.size(),
    });
  }
  return out;
}

svg::source::SourceView AttachOrFallback(svg::SVGDocument document) {
  auto attached = svg::source::SourceView::Attach(document, EditorSourceViewOptions());
  if (attached.has_value()) {
    return std::move(*attached);
  }
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto empty = svg::source::SourceView::Open(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)", sink,
                                             EditorSourceViewOptions());
  UTILS_RELEASE_ASSERT_MSG(empty.hasResult(), "Failed to open fallback SourceView");
  return std::move(empty.result());
}

std::vector<ParseDiagnostic> CopyWarnings(const ParseWarningSink& sink) {
  const auto& warnings = sink.warnings();
  const std::size_t count = std::min(warnings.size(), kMaxPublishedParseDiagnostics);
  return std::vector<ParseDiagnostic>(warnings.begin(), warnings.begin() + count);
}

bool ExceedsReplacementBatchNodeLimit(svg::SVGDocument& document, const EditorCommand& command) {
  const std::uint64_t remaining = document.xmlDocument().remainingSourceEditTreeNodeBudget();
  std::uint64_t needed = 0;
  for (const EditorCommand::ElementReplacement& replacement : command.replacements) {
    std::vector<svg::SVGElement> pending{replacement.replacement};
    while (!pending.empty()) {
      svg::SVGElement element = pending.back();
      pending.pop_back();
      if (needed == remaining) {
        return true;
      }
      ++needed;
      for (std::optional<svg::SVGElement> child = element.firstChild(); child.has_value();
           child = child->nextSibling()) {
        pending.push_back(*child);
      }
    }
  }
  return false;
}

// Removing each original must not be refused once its replacement is staged, so check every
// condition removal depends on before staging anything.
bool OriginalsAreRemovable(const EditorCommand& command,
                           const svg::source::SourceView& sourceView) {
  std::vector<Entity> originals;
  originals.reserve(command.replacements.size());
  for (const EditorCommand::ElementReplacement& replacement : command.replacements) {
    if (!sourceView.nodeRange(replacement.original).has_value() ||
        replacement.original.parentElement() != std::optional(replacement.parent)) {
      return false;
    }
    const Entity entity = replacement.original.entityHandle().entity();
    if (std::find(originals.begin(), originals.end(), entity) != originals.end()) {
      return false;
    }
    originals.push_back(entity);
  }
  // A nested original's source range moves with its ancestor's removal.
  for (const EditorCommand::ElementReplacement& replacement : command.replacements) {
    for (std::optional<svg::SVGElement> ancestor = replacement.parent; ancestor.has_value();
         ancestor = ancestor->parentElement()) {
      if (std::find(originals.begin(), originals.end(), ancestor->entityHandle().entity()) !=
          originals.end()) {
        return false;
      }
    }
  }
  return true;
}

struct ReplacementBatchEdits {
  bool failed = false;
  bool sourceRestored = false;
  std::optional<ParseDiagnostic> failure;
  std::vector<xml::XMLSourceDelta> sourceDeltas;
};

void AppendConvertedDeltas(ReplacementBatchEdits& edits,
                           const std::vector<svg::source::SourceByteDelta>& deltas) {
  std::vector<xml::XMLSourceDelta> converted = ConvertByteDeltas(deltas);
  edits.sourceDeltas.insert(edits.sourceDeltas.end(), converted.begin(), converted.end());
}

void EnsureXmlElementSubtree(svg::SVGDocument& document, svg::SVGElement root) {
  xml::XMLDocument xmlDoc = document.xmlDocument();
  std::vector<svg::SVGElement> stack{root};
  while (!stack.empty()) {
    svg::SVGElement cur = stack.back();
    stack.pop_back();
    EntityHandle handle = cur.entityHandle();
    if (!xml::XMLNode::TryCast(handle).has_value()) {
      (void)xml::XMLNode::CreateElementNodeOn(xmlDoc, handle, cur.tagName());
    }
    for (std::optional<svg::SVGElement> child = cur.firstChild(); child.has_value();
         child = child->nextSibling()) {
      stack.push_back(*child);
    }
  }
}

ReplacementBatchEdits ApplyReplacementBatchEdits(svg::source::SourceView& sourceView,
                                                 const EditorCommand& command,
                                                 std::string_view sourceBefore) {
  ReplacementBatchEdits edits;
  svg::SVGDocument& document = sourceView.document();
  // Nested DOM setters reuse this scope; no reader can observe a partial batch.
  [[maybe_unused]] svg::DocumentWriteAccess access = document.writeAccess();
  if (sourceView.sourceText() != sourceBefore) {
    edits.failed = true;
    edits.sourceRestored = true;
    return edits;
  }
  if (!OriginalsAreRemovable(command, sourceView)) {
    edits.failure = ParseDiagnostic::Warning(
        "Text-to-outline selection no longer matches the document", FileOffset::Offset(0));
    edits.failed = true;
    edits.sourceRestored = true;
    return edits;
  }
  if (ExceedsReplacementBatchNodeLimit(document, command)) {
    edits.failure = ParseDiagnostic::Warning(
        "Text-to-outline selection exceeds the tree-node limit", FileOffset::Offset(0));
    edits.failed = true;
    edits.sourceRestored = true;
    return edits;
  }

  std::vector<svg::source::SourceView::ElementReplacement> batch;
  batch.reserve(command.replacements.size());
  for (const EditorCommand::ElementReplacement& replacement : command.replacements) {
    batch.push_back(svg::source::SourceView::ElementReplacement{
        .parent = replacement.parent,
        .original = replacement.original,
        .replacement = replacement.replacement,
    });
  }
  if (const Expected<void, DomError> ok = sourceView.replaceElements(batch); !ok.has_value()) {
    edits.failure = ParseDiagnostic::Warning(ok.error().message, FileOffset::Offset(0));
    edits.failed = true;
    edits.sourceRestored = sourceView.sourceText() == sourceBefore;
    return edits;
  }
  AppendConvertedDeltas(edits, sourceView.takePendingByteDeltas());
  return edits;
}

bool DeferredCommandIsLocked(const EditorCommand& command) {
  if (!command.deferLayerLockCheck) {
    return false;
  }
  if (command.kind == EditorCommand::Kind::ReplaceElements) {
    return std::any_of(command.replacements.begin(), command.replacements.end(),
                       [](const EditorCommand::ElementReplacement& replacement) {
                         return IsLocked(replacement.original);
                       });
  }
  return command.element.has_value() && IsLocked(*command.element);
}

bool InvalidatesExistingCompositedPixels(const EditorCommand& command) {
  if (!command.element.has_value()) {
    return false;
  }
  return command.kind == EditorCommand::Kind::SetAttribute ||
         command.kind == EditorCommand::Kind::RemoveAttribute ||
         command.kind == EditorCommand::Kind::SetTextContent;
}

bool IsElementMutationCommand(EditorCommand::Kind kind) {
  return kind == EditorCommand::Kind::SetTransform || kind == EditorCommand::Kind::SetAttribute ||
         kind == EditorCommand::Kind::RemoveAttribute ||
         kind == EditorCommand::Kind::InsertElement || kind == EditorCommand::Kind::DeleteElement;
}

struct ResolvedSpanEdit {
  std::size_t docStart = 0;
  std::size_t docEnd = 0;
  std::string replacement;
};

std::optional<std::vector<ResolvedSpanEdit>> ResolveTextSpanEdits(
    const svg::source::SourceView& sourceView, const svg::SVGElement& textElement,
    const std::vector<EditorCommand::TextSpanEdit>& edits) {
  const std::optional<SourceRange> targetRange = sourceView.valueRange(textElement);
  if (!targetRange.has_value() || !targetRange->start.offset.has_value() ||
      !targetRange->end.offset.has_value()) {
    return std::nullopt;
  }
  std::vector<ResolvedSpanEdit> resolved;
  resolved.reserve(edits.size());
  for (const EditorCommand::TextSpanEdit& edit : edits) {
    const std::size_t base = *targetRange->start.offset;
    const std::size_t length = *targetRange->end.offset - base;
    if (edit.startOffset > edit.endOffset || edit.endOffset > length) {
      return std::nullopt;
    }
    resolved.push_back(ResolvedSpanEdit{
        .docStart = base + edit.startOffset,
        .docEnd = base + edit.endOffset,
        .replacement = edit.replacement,
    });
  }
  return resolved;
}

}  // namespace

AsyncSVGDocument::AsyncSVGDocument() = default;

void AsyncSVGDocument::publishParseDiagnostics(std::vector<ParseDiagnostic> warnings,
                                               std::optional<ParseDiagnostic> fatalError) {
  lastParseError_ = fatalError;
  if (warnings.size() > kMaxPublishedParseDiagnostics) {
    warnings.resize(kMaxPublishedParseDiagnostics);
  }
  if (fatalError.has_value() && warnings.size() == kMaxPublishedParseDiagnostics) {
    warnings.pop_back();
  }
  parseDiagnostics_ = std::move(warnings);
  if (fatalError.has_value()) {
    parseDiagnostics_.push_back(std::move(*fatalError));
  }
  ++parseDiagnosticsRevision_;
}

void AsyncSVGDocument::drainSourceViewDeltas(bool recordUndoChanges) {
  if (!sourceView_.has_value()) {
    return;
  }
  const std::vector<svg::source::SourceByteDelta> raw = sourceView_->takePendingByteDeltas();
  if (recordUndoChanges) {
    for (const svg::source::SourceByteDelta& delta : raw) {
      lastFlushResult_.undoChanges.push_back(UndoTextChange{
          .offset = delta.paneStart,
          .oldBytes = delta.oldText,
          .newBytes = delta.newText,
      });
    }
  }
  const std::vector<xml::XMLSourceDelta> converted = ConvertByteDeltas(raw);
  lastFlushResult_.sourceDeltas.insert(lastFlushResult_.sourceDeltas.end(), converted.begin(),
                                       converted.end());
}

void AsyncSVGDocument::setDocument(svg::source::SourceView sourceView) {
  sourceView_.emplace(std::move(sourceView));
  queue_.clear();
  unmirroredSourceDeltas_.clear();
  unmirroredSourceDeltasOverflowed_ = false;
  lastEditExceededLimit_ = false;
  pendingLockedLimitDraft_.reset();
  publishParseDiagnostics({}, std::nullopt);
  pendingStructuralRemap_.clear();
  frameVersion_.fetch_add(1, std::memory_order_release);
  documentGeneration_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
}

void AsyncSVGDocument::setDocument(svg::SVGDocument document) {
  setDocument(AttachOrFallback(std::move(document)));
}

AsyncSVGDocument::ReplaceKind AsyncSVGDocument::setDocumentMaybeStructural(
    svg::source::SourceView newSourceView) {
  if (!sourceView_.has_value()) {
    setDocument(std::move(newSourceView));
    return ReplaceKind::FullReplace;
  }
  const std::optional<Vector2i> preservedCanvasSize = sourceView_->document().canvasSizeOverride();

  auto remap = svg::compositor::BuildStructuralEntityRemap(sourceView_->document(),
                                                           newSourceView.document());
  const bool structural = !remap.empty();
  if (structural && preservedCanvasSize.has_value()) {
    newSourceView.document().setCanvasSize(preservedCanvasSize->x, preservedCanvasSize->y);
  }

  sourceView_.emplace(std::move(newSourceView));
  queue_.clear();
  unmirroredSourceDeltas_.clear();
  unmirroredSourceDeltasOverflowed_ = false;
  lastEditExceededLimit_ = false;
  pendingLockedLimitDraft_.reset();
  publishParseDiagnostics({}, std::nullopt);
  frameVersion_.fetch_add(1, std::memory_order_release);
  documentGeneration_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;

  if (structural) {
    pendingStructuralRemap_ = std::move(remap);
    return ReplaceKind::Structural;
  }
  pendingStructuralRemap_.clear();
  return ReplaceKind::FullReplace;
}

AsyncSVGDocument::ReplaceKind AsyncSVGDocument::setDocumentMaybeStructural(
    svg::SVGDocument newDocument) {
  return setDocumentMaybeStructural(AttachOrFallback(std::move(newDocument)));
}

void AsyncSVGDocument::appendUnmirroredSourceDeltas(
    const std::vector<xml::XMLSourceDelta>& sourceDeltas) {
  if (unmirroredSourceDeltasOverflowed_) {
    return;
  }

  if (unmirroredSourceDeltas_.size() + sourceDeltas.size() > kMaxUnmirroredSourceDeltas) {
    unmirroredSourceDeltas_.clear();
    unmirroredSourceDeltas_.shrink_to_fit();
    unmirroredSourceDeltasOverflowed_ = true;
    return;
  }

  unmirroredSourceDeltas_.insert(unmirroredSourceDeltas_.end(), sourceDeltas.begin(),
                                 sourceDeltas.end());
}

bool AsyncSVGDocument::flushFrame() {
  lastFlushResult_ = {};
  materializePendingLockedLimitDraft();
  if (queue_.empty()) {
    return false;
  }

  auto queueFlush = queue_.flush();
  if (queueFlush.effectiveCommands.empty()) {
    return false;
  }

  lastFlushResult_ = FlushResult{
      .appliedCommands = false,
      .onlyTransformCommands = true,
      .replacedDocument = queueFlush.hadReplaceDocument,
      .preserveUndoOnReparse = queueFlush.preserveUndoOnReparse,
  };
  std::unordered_map<Entity, Entity> activeStructuralRemap;
  const std::span<EditorCommand> commands(queueFlush.effectiveCommands);
  for (std::size_t i = 0; i < commands.size(); ++i) {
    if (const std::size_t batchCount = countContiguousDeleteBatch(commands.subspan(i));
        batchCount >= 2) {
      applyDeleteBatch(commands.subspan(i, batchCount), activeStructuralRemap);
      i += batchCount - 1;
      continue;
    }
    if (applyQueuedCommand(commands[i], activeStructuralRemap)) {
      break;
    }
  }

  if (!lastFlushResult_.appliedCommands) {
    std::string pasteError = std::move(lastFlushResult_.pasteError);
    lastFlushResult_ = {};
    lastFlushResult_.pasteError = std::move(pasteError);
    return false;
  }
  if (!lastFlushResult_.onlyTransformCommands) {
    ++nonTransformRevision_;
  }
  appendUnmirroredSourceDeltas(lastFlushResult_.sourceDeltas);
  frameVersion_.fetch_add(1, std::memory_order_release);
  return true;
}

bool AsyncSVGDocument::applyQueuedCommand(
    EditorCommand& command, std::unordered_map<Entity, Entity>& activeStructuralRemap) {
  if (!activeStructuralRemap.empty()) {
    remapCommandTargets(&command, activeStructuralRemap);
  }
  if (DeferredCommandIsLocked(command)) {
    return false;
  }
  // A replacement batch or paste can be refused without changing the document.
  if (command.kind != EditorCommand::Kind::ReplaceElements &&
      command.kind != EditorCommand::Kind::PasteShapes) {
    recordAppliedCommand(command);
  }
  applyOne(command);
  if (lastFlushResult_.rolledBackReplacementBatch) {
    // The rollback replaced the document. Later handles belong to the old entity space.
    return true;
  }
  if (command.kind == EditorCommand::Kind::ReplaceDocument) {
    activeStructuralRemap = pendingStructuralRemap_;
  }
  return false;
}

std::size_t AsyncSVGDocument::countContiguousDeleteBatch(
    std::span<const EditorCommand> remaining) const {
  if (!sourceView_.has_value()) {
    return 0;
  }
  std::size_t count = 0;
  while (count < remaining.size() && remaining[count].kind == EditorCommand::Kind::DeleteElement) {
    ++count;
  }
  return count;
}

void AsyncSVGDocument::applyDeleteBatch(
    std::span<EditorCommand> run, const std::unordered_map<Entity, Entity>& activeStructuralRemap) {
  std::vector<svg::SVGElement> elements;
  elements.reserve(run.size());
  for (EditorCommand& command : run) {
    if (!activeStructuralRemap.empty()) {
      remapCommandTargets(&command, activeStructuralRemap);
    }
    if (DeferredCommandIsLocked(command)) {
      continue;
    }
    recordAppliedCommand(command);
    if (command.element.has_value()) {
      elements.push_back(*command.element);
    }
  }

  if (elements.empty()) {
    return;
  }

  {
    [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
    sourceView_->document().removeElements(elements);
  }
  drainSourceViewDeltas();
}

void AsyncSVGDocument::recordAppliedCommand(const EditorCommand& cmd) {
  lastFlushResult_.appliedCommands = true;
  lastFlushResult_.onlyTransformCommands &= (cmd.kind == EditorCommand::Kind::SetTransform ||
                                             cmd.kind == EditorCommand::Kind::SettleTransform);
  if (cmd.kind == EditorCommand::Kind::DeleteElement) {
    lastFlushResult_.removedElements = true;
  }
  if (InvalidatesExistingCompositedPixels(cmd)) {
    lastFlushResult_.cacheInvalidatedElements.push_back(cmd.element->entity());
  }
}

bool AsyncSVGDocument::dispatchMouseEvent(svg::EventType type, const svg::SVGElement& target,
                                          std::span<const svg::SVGElement> instancePath) {
  if (!sourceView_.has_value()) {
    return false;
  }
  const auto access = sourceView_->document().tryWriteAccess();
  if (!access.has_value() ||
      !sourceView_->document().dispatchMouseEvent(type, target, instancePath)) {
    return false;
  }
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

bool AsyncSVGDocument::restartAnimations() {
  if (!sourceView_.has_value()) {
    return false;
  }
  const auto access = sourceView_->document().tryWriteAccess();
  if (!access.has_value()) {
    return false;
  }
  sourceView_->document().restartAnimations();
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

std::optional<AsyncSVGDocument::PreviewRange> AsyncSVGDocument::previewRange() {
  if (!sourceView_.has_value()) {
    return std::nullopt;
  }
  const auto access = sourceView_->document().tryWriteAccess();
  if (!access) {
    return std::nullopt;
  }
  auto [duration, loops] = svg::internal::PreviewRange(access->registry());
  return PreviewRange{duration, loops};
}

AsyncSVGDocument::AnimationFrameSchedule AsyncSVGDocument::nextAnimationFrameSchedule() {
  if (!sourceView_.has_value()) {
    return {};
  }
  const auto access = sourceView_->document().tryWriteAccess();
  if (!access.has_value()) {
    return {};
  }
  Registry& registry = access->registry();
  return AnimationFrameSchedule{
      .available = true,
      .currentTime = sourceView_->document().currentTime(),
      .nextFrameTime = svg::internal::NextAnimationFrameTime(registry),
  };
}

bool AsyncSVGDocument::setAnimationTime(double seconds) {
  if (!sourceView_.has_value() || !std::isfinite(seconds)) {
    return false;
  }
  const auto access = sourceView_->document().tryWriteAccess();
  if (!access.has_value() || sourceView_->document().currentTime() == seconds) {
    return false;
  }
  sourceView_->document().setTime(seconds);
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

bool AsyncSVGDocument::refreshFontResources() {
  if (!sourceView_.has_value() || !sourceView_->document().refreshFontResources()) {
    return false;
  }
  ++fontResourceRevision_;
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

void AsyncSVGDocument::remapCommandTargets(EditorCommand* command,
                                           const std::unordered_map<Entity, Entity>& remap) {
  if (!sourceView_.has_value() || command == nullptr) {
    return;
  }

  Registry& registry = sourceView_->document().unsafeRegistry();
  auto remapElement = [&](std::optional<svg::SVGElement>* element) {
    if (element == nullptr || !element->has_value()) {
      return;
    }

    const Entity oldEntity = (*element)->entity();
    auto it = remap.find(oldEntity);
    if (it == remap.end() || it->second == entt::null || !registry.valid(it->second)) {
      return;
    }

    *element = svg::SVGElement(EntityHandle(registry, it->second));
  };

  remapElement(&command->element);
  remapElement(&command->parentElement);
  remapElement(&command->referenceElement);
  for (EditorCommand::ElementReplacement& replacement : command->replacements) {
    std::optional<svg::SVGElement> parent = replacement.parent;
    std::optional<svg::SVGElement> original = replacement.original;
    std::optional<svg::SVGElement> next = replacement.replacement;
    remapElement(&parent);
    remapElement(&original);
    remapElement(&next);
    replacement = EditorCommand::ElementReplacement{*parent, *original, *next};
  }
}

xml::ApplySourceEditResult AsyncSVGDocument::applySourceEdit(const svg::source::SourceEdit& edit) {
  xml::ApplySourceEditResult result;
  if (!sourceView_.has_value()) {
    result.diagnostic = ParseDiagnostic::Error("Cannot apply source edit without a loaded document",
                                               FileOffset::Offset(edit.start));
    publishParseDiagnostics({}, result.diagnostic);
    return result;
  }

  const svg::source::SourceEditResult editResult = sourceView_->applyEdit(edit);
  result.applied = editResult.accepted;
  result.limitExceeded = editResult.limitExceeded;
  result.diagnostic = editResult.diagnostic;
  result.sourceDeltas = ConvertByteDeltas(sourceView_->takePendingByteDeltas());
  if (editResult.refused && editResult.diagnostic.has_value() &&
      editResult.diagnostic->reason == "Document is currently locked for shared reading") {
    const std::string currentPane = sourceView_->paneText();
    if (edit.start <= currentPane.size() && edit.end <= currentPane.size() &&
        edit.start <= edit.end) {
      const svg::source::SourceView::Options opts = EditorSourceViewOptions();
      std::string candidatePane = currentPane;
      candidatePane.replace(edit.start, edit.end - edit.start, edit.replacement);
      if (candidatePane.size() > opts.maximumSourceSize) {
        const ParseDiagnostic limitDiag = ParseDiagnostic::Error(
            "Source text exceeds maximum configured size",
            SourceRange{FileOffset::Offset(edit.start), FileOffset::Offset(edit.end)});
        result.limitExceeded = true;
        result.diagnostic = limitDiag;
        lastEditExceededLimit_ = true;
        pendingLockedLimitDraft_ = edit;
        publishParseDiagnostics({}, limitDiag);
        return result;
      }
      xml::XMLParser::Options xmlOpts;
      xmlOpts.maximumInputSize = opts.maximumSourceSize;
      xmlOpts.maxElements = opts.parseOptions.maximumTreeNodes;
      xmlOpts.maxNestingDepth = static_cast<int>(
          std::min<std::size_t>(opts.parseOptions.maximumTreeDepth,
                                static_cast<std::size_t>(std::numeric_limits<int>::max())));
      xmlOpts.maxEntitySubstitutions = opts.maxEntitySubstitutions;
      xmlOpts.trackSourceOffsets = false;
      const ParseResult<xml::XMLDocument> probe = xml::XMLParser::Parse(candidatePane, xmlOpts);
      if (probe.hasError()) {
        const bool isLimit = IsLimitDiagnosticReason(probe.error().reason);
        result.limitExceeded = isLimit;
        result.diagnostic = probe.error();
        if (isLimit) {
          lastEditExceededLimit_ = true;
          pendingLockedLimitDraft_ = edit;
        }
        publishParseDiagnostics({}, probe.error());
      }
      return result;
    }
  }
  if (!editResult.refused) {
    pendingLockedLimitDraft_.reset();
  }
  if (editResult.limitExceeded) {
    lastEditExceededLimit_ = true;
    publishParseDiagnostics({}, editResult.diagnostic);
  } else {
    if (editResult.accepted) {
      lastEditExceededLimit_ = false;
    }
    publishParseDiagnostics(
        {}, sourceView_->hasDrafts() ? sourceView_->latestDiagnostic() : result.diagnostic);
  }

  if (result.applied) {
    frameVersion_.fetch_add(1, std::memory_order_release);
    ++nonTransformRevision_;
  }

  return result;
}

void AsyncSVGDocument::materializePendingLockedLimitDraft() {
  if (!pendingLockedLimitDraft_.has_value() || !sourceView_.has_value()) {
    return;
  }
  svg::source::SourceEdit draftEdit = *pendingLockedLimitDraft_;
  draftEdit.expectedVersion.reset();
  draftEdit.allowFullDocumentReparse = false;
  const svg::source::SourceEditResult applied = sourceView_->applyEdit(draftEdit);
  if (!applied.refused || !applied.diagnostic.has_value() ||
      applied.diagnostic->reason != "Document is currently locked for shared reading") {
    pendingLockedLimitDraft_.reset();
    lastEditExceededLimit_ = applied.limitExceeded || sourceView_->hasLimitError();
    publishParseDiagnostics(
        {}, sourceView_->hasDrafts() ? sourceView_->latestDiagnostic() : applied.diagnostic);
  }
}

void AsyncSVGDocument::discardRefusedEditDiagnostic() {
  lastEditExceededLimit_ = false;
  pendingLockedLimitDraft_.reset();
  if (sourceView_.has_value()) {
    sourceView_->clearLimitDrafts();
    publishParseDiagnostics({}, sourceView_->latestDiagnostic());
  }
}

bool AsyncSVGDocument::loadFromString(std::string_view svgBytes) {
  ParseWarningSink sink;
  auto result = svg::source::SourceView::Open(svgBytes, sink, EditorSourceViewOptions());
  if (result.hasError()) {
    publishParseDiagnostics(CopyWarnings(sink), std::move(result.error()));
    return false;
  }
  setDocument(std::move(result.result()));
  publishParseDiagnostics(CopyWarnings(sink), std::nullopt);
  return true;
}

void AsyncSVGDocument::applyReplacementBatch(const EditorCommand& command) {
  if (command.replacements.empty() || !sourceView_.has_value()) {
    return;
  }

  const std::string sourceBefore(sourceView_->sourceText());
  const bool priorApplied = lastFlushResult_.appliedCommands;
  ReplacementBatchEdits edits = ApplyReplacementBatchEdits(*sourceView_, command, sourceBefore);
  if (!edits.failed) {
    lastFlushResult_.sourceDeltas.insert(lastFlushResult_.sourceDeltas.end(),
                                         edits.sourceDeltas.begin(), edits.sourceDeltas.end());
    recordAppliedCommand(command);
    lastFlushResult_.removedElements = true;
    return;
  }

  if (!edits.sourceRestored) {
    ParseWarningSink rollbackSink;
    auto rollbackParsed =
        svg::source::SourceView::Open(sourceBefore, rollbackSink, EditorSourceViewOptions());
    if (rollbackParsed.hasError()) {
      publishParseDiagnostics(CopyWarnings(rollbackSink), std::move(rollbackParsed.error()));
      return;
    }
    (void)setDocumentMaybeStructural(std::move(rollbackParsed).result());
    lastFlushResult_.sourceDeltas.clear();
    recordAppliedCommand(command);
    lastFlushResult_.replacedDocument = true;
    lastFlushResult_.preserveUndoOnReparse = true;
    lastFlushResult_.rolledBackReplacementBatch = true;
    lastFlushResult_.hadPriorAppliedCommandsOnRollback = priorApplied;
  }
  const ParseDiagnostic refusal = edits.failure.value_or(
      ParseDiagnostic::Error("Text-to-outline batch was refused", FileOffset::Offset(0)));
  publishParseDiagnostics({ParseDiagnostic::Warning(refusal.reason, refusal.range)}, std::nullopt);
}

void AsyncSVGDocument::applyInsertText(const EditorCommand& command) {
  if (!command.parentElement.has_value() || !command.element.has_value() ||
      !sourceView_.has_value()) {
    return;
  }
  [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
  svg::SVGElement parent = *command.parentElement;
  svg::SVGElement textElement = *command.element;
  EnsureXmlElementSubtree(sourceView_->document(), textElement);
  if (const Expected<void, DomError> inserted =
          parent.insertBefore(textElement, command.referenceElement);
      !inserted.has_value()) {
    publishParseDiagnostics(
        {}, ParseDiagnostic::Error(inserted.error().message, FileOffset::Offset(0)));
  }
  if (textElement.isa<svg::SVGTextContentElement>() && !command.textContent.empty()) {
    if (const Expected<void, DomError> set = textElement.setTextContent(command.textContent);
        !set.has_value() && !lastParseError_.has_value()) {
      publishParseDiagnostics({},
                              ParseDiagnostic::Error(set.error().message, FileOffset::Offset(0)));
    }
  }
  drainSourceViewDeltas();
}

void AsyncSVGDocument::applyPasteShapes(const EditorCommand& command) {
  if (!sourceView_.has_value()) {
    return;
  }
  const PastePlacement placement =
      command.pasteInFront ? PastePlacement::InFrontNoOffset : PastePlacement::EndOfRootOffset;
  PasteShapesResult pasteResult =
      pasteShapes(sourceView_->document(), command.pastePayload, placement, command.parentElement);
  if (!pasteResult.ok) {
    lastFlushResult_.pasteError = std::move(pasteResult.error);
    return;
  }
  recordAppliedCommand(command);
  drainSourceViewDeltas();
  if (lastFlushResult_.sourceDeltas.empty()) {
    lastFlushResult_.sourceDeltas.insert(lastFlushResult_.sourceDeltas.end(),
                                         pasteResult.sourceDeltas.begin(),
                                         pasteResult.sourceDeltas.end());
  }
  lastFlushResult_.pastedElements = std::move(pasteResult.pastedElements);
}

void AsyncSVGDocument::applyReplaceDocument(const EditorCommand& command) {
  ParseWarningSink sink;
  auto result = svg::source::SourceView::Open(command.bytes, sink, EditorSourceViewOptions());
  if (result.hasError()) {
    if (command.preserveUndoOnReparse && sourceView_.has_value()) {
      const std::string currentPane = sourceView_->paneText();
      std::string targetPane = command.bytes;
      if (!currentPane.empty() && currentPane.back() == '\n' &&
          (targetPane.empty() || targetPane.back() != '\n')) {
        targetPane.push_back('\n');
      }
      std::size_t prefix = 0;
      const std::size_t commonLimit = std::min(currentPane.size(), targetPane.size());
      while (prefix < commonLimit && currentPane[prefix] == targetPane[prefix]) {
        ++prefix;
      }
      std::size_t oldEnd = currentPane.size();
      std::size_t newEnd = targetPane.size();
      while (oldEnd > prefix && newEnd > prefix &&
             currentPane[oldEnd - 1] == targetPane[newEnd - 1]) {
        --oldEnd;
        --newEnd;
      }
      lastFlushResult_.replacedDocument = false;
      if (prefix == oldEnd && prefix == newEnd && sourceView_->hasDrafts()) {
        lastEditExceededLimit_ = sourceView_->hasLimitError();
        publishParseDiagnostics(CopyWarnings(sink), sourceView_->latestDiagnostic());
        return;
      }
      const xml::ApplySourceEditResult fallback = applySourceEdit(svg::source::SourceEdit{
          .start = prefix,
          .end = oldEnd,
          .replacement = targetPane.substr(prefix, newEnd - prefix),
          .allowFullDocumentReparse = false,
      });
      if (fallback.applied || sourceView_->hasDrafts()) {
        return;
      }
    }
    lastEditExceededLimit_ = IsLimitDiagnosticReason(result.error().reason);
    publishParseDiagnostics(CopyWarnings(sink), std::move(result.error()));
    return;
  }
  (void)setDocumentMaybeStructural(std::move(result).result());
  publishParseDiagnostics(CopyWarnings(sink), std::nullopt);
}

std::optional<ParseDiagnostic> InsertElementAndProjectIfDetached(
    svg::SVGDocument& document, svg::SVGElement parent, svg::SVGElement element,
    const std::optional<svg::SVGElement>& referenceElement) {
  EnsureXmlElementSubtree(document, element);
  if (const Expected<void, DomError> inserted = parent.insertBefore(element, referenceElement);
      !inserted.has_value()) {
    return ParseDiagnostic::Error(inserted.error().message, FileOffset::Offset(0));
  }
  if (const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(element.entityHandle())) {
    return svg::internal::ProjectXMLSubtree(document, *node, /*contentsReparsed=*/true);
  }
  return std::nullopt;
}

void AsyncSVGDocument::applyElementMutation(const EditorCommand& command) {
  if (!command.element.has_value() || !sourceView_.has_value()) {
    return;
  }
  [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
  svg::SVGElement element = *command.element;
  if (command.kind == EditorCommand::Kind::SetTransform) {
    svg::internal::SetTransientElementTransform(element, command.transform);
    return;
  }
  if (command.kind == EditorCommand::Kind::SetAttribute) {
    (void)element.setAttribute(
        xml::XMLQualifiedNameRef(std::string_view(command.attributeNamespacePrefix),
                                 std::string_view(command.attributeName)),
        command.attributeValue);
  } else if (command.kind == EditorCommand::Kind::RemoveAttribute) {
    element.removeAttribute(xml::XMLQualifiedNameRef(command.attributeName));
  } else if (command.kind == EditorCommand::Kind::InsertElement &&
             command.parentElement.has_value()) {
    if (std::optional<ParseDiagnostic> diag = InsertElementAndProjectIfDetached(
            sourceView_->document(), *command.parentElement, element, command.referenceElement);
        diag.has_value()) {
      publishParseDiagnostics({}, std::move(*diag));
    }
  } else if (command.kind == EditorCommand::Kind::DeleteElement) {
    element.remove();
  }
  drainSourceViewDeltas();
}

void AsyncSVGDocument::applySetTextContent(const EditorCommand& command) {
  if (!command.element.has_value() || !sourceView_.has_value()) {
    return;
  }
  [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
  svg::SVGElement textElement = *command.element;
  if (!command.textSpanEdits.empty()) {
    if (std::optional<std::vector<ResolvedSpanEdit>> resolved =
            ResolveTextSpanEdits(*sourceView_, textElement, command.textSpanEdits);
        resolved.has_value() && !resolved->empty()) {
      std::sort(resolved->begin(), resolved->end(),
                [](const ResolvedSpanEdit& a, const ResolvedSpanEdit& b) {
                  return a.docStart > b.docStart;
                });
      for (const ResolvedSpanEdit& edit : *resolved) {
        (void)sourceView_->applyEdit(svg::source::SourceEdit{
            .start = edit.docStart,
            .end = edit.docEnd,
            .replacement = edit.replacement,
        });
      }
      drainSourceViewDeltas();
      if (const std::optional<ParseDiagnostic> diag = sourceView_->latestDiagnostic();
          diag.has_value() && !lastParseError_.has_value()) {
        publishParseDiagnostics({}, diag);
      }
      return;
    }
  }
  if (const Expected<void, DomError> set = textElement.setTextContent(command.textContent);
      !set.has_value() && !lastParseError_.has_value()) {
    publishParseDiagnostics({}, ParseDiagnostic::Error(set.error().message, FileOffset::Offset(0)));
  }
  drainSourceViewDeltas();
}

namespace {

void SettleInlineStyleTransform(svg::SVGElement& element,
                                const EditorCommand::SettleTransformPayload& settle) {
  if (settle.restoreSourceStyleAttributeValue) {
    if (settle.sourceStyleAttributeValue.has_value()) {
      (void)element.setAttribute("style", *settle.sourceStyleAttributeValue);
    } else {
      element.removeAttribute("style");
    }
    return;
  }
  std::optional<RcString> baseStyle = element.getAttribute("style");
  if (!baseStyle.has_value()) {
    baseStyle = settle.sourceStyleAttributeValue;
  }
  std::string update = "transform: " + std::string(serializeTransformForCssStyle(settle.transform));
  if (settle.writesImportantInlineStyle) {
    update += " !important";
  }
  const std::vector<css::Declaration> updateDecls = css::CSS::ParseStyleAttribute(update);
  const std::vector<css::Declaration> existingDecls = css::CSS::ParseStyleAttribute(
      baseStyle.has_value() ? std::string_view(*baseStyle) : std::string_view());
  (void)element.setAttribute("style", css::mergeStyleDeclarations(existingDecls, updateDecls));
}

void SettleTransformAttribute(svg::SVGElement& element,
                              const EditorCommand::SettleTransformPayload& settle) {
  if (settle.restoreSourceTransformAttributeValue) {
    if (settle.sourceTransformAttributeValue.has_value()) {
      (void)element.setAttribute("transform", *settle.sourceTransformAttributeValue);
    } else {
      element.removeAttribute("transform");
    }
    return;
  }
  const RcString serialized =
      settle.fullPrecision
          ? (settle.transform.isIdentity() ? RcString() : toSVGTransformString(settle.transform))
          : serializeTransformForWriteback(settle.sourceTransformAttributeValue, settle.transform);
  if (std::string_view(serialized).empty()) {
    element.removeAttribute("transform");
  } else {
    (void)element.setAttribute("transform", serialized);
  }
}

bool PaneMatchesOldBytes(std::string_view pane, const UndoTextChange& change) {
  return change.offset <= pane.size() && change.oldBytes.size() <= pane.size() - change.offset &&
         pane.substr(change.offset, change.oldBytes.size()) == change.oldBytes;
}

void RollbackAppliedUndoPrefix(svg::source::SourceView& view,
                               const std::vector<UndoTextChange>& changes,
                               std::size_t appliedCount) {
  for (std::size_t i = appliedCount; i > 0; --i) {
    const UndoTextChange& change = changes[i - 1u];
    (void)view.applyEdit(svg::source::SourceEdit{
        .start = change.offset,
        .end = change.offset + change.newBytes.size(),
        .replacement = change.oldBytes,
        .allowFullDocumentReparse = true,
    });
  }
}

}  // namespace

void AsyncSVGDocument::applySettleTransform(const EditorCommand& command) {
  if (!command.element.has_value() || !sourceView_.has_value()) {
    return;
  }
  [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
  svg::SVGElement element = *command.element;
  svg::internal::ClearTransientElementTransform(element);
  if (command.settleTransform.writesToInlineStyle) {
    SettleInlineStyleTransform(element, command.settleTransform);
  } else {
    SettleTransformAttribute(element, command.settleTransform);
  }
  drainSourceViewDeltas(!command.suppressUndoDeltaRecording);
}

void AsyncSVGDocument::applyUndoStep(const EditorCommand& command) {
  if (!command.undoStep.has_value() || !sourceView_.has_value()) {
    return;
  }
  materializePendingLockedLimitDraft();
  const UndoStep& step = *command.undoStep;
  std::size_t appliedCount = 0;
  for (const UndoTextChange& change : step.changes) {
    const std::string currentPane = sourceView_->paneText();
    if (!PaneMatchesOldBytes(currentPane, change)) {
      RollbackAppliedUndoPrefix(*sourceView_, step.changes, appliedCount);
      drainSourceViewDeltas(/*recordUndoChanges=*/false);
      lastFlushResult_.undoStepFailed = true;
      publishParseDiagnostics({}, ParseDiagnostic::Warning("Undo step did not match current source",
                                                           FileOffset::Offset(change.offset)));
      return;
    }
    const svg::source::SourceEditResult editResult = sourceView_->applyEdit(svg::source::SourceEdit{
        .start = change.offset,
        .end = change.offset + change.oldBytes.size(),
        .replacement = change.newBytes,
        .allowFullDocumentReparse = true,
    });
    if (editResult.refused) {
      RollbackAppliedUndoPrefix(*sourceView_, step.changes, appliedCount);
      drainSourceViewDeltas(/*recordUndoChanges=*/false);
      lastFlushResult_.undoStepFailed = true;
      publishParseDiagnostics({}, editResult.diagnostic);
      return;
    }
    ++appliedCount;
  }
  drainSourceViewDeltas(/*recordUndoChanges=*/false);
  lastEditExceededLimit_ = sourceView_->hasLimitError();
  publishParseDiagnostics({}, sourceView_->latestDiagnostic());
  lastFlushResult_.forceWholeSourceMirror = true;
  lastFlushResult_.appliedUndoStep = true;
  if (step.restoreSelection || !step.selectionAfter.empty()) {
    lastFlushResult_.undoSelectionAfter = step.selectionAfter;
  }
  lastFlushResult_.undoCursorAfter = step.cursorAfter;
}

void AsyncSVGDocument::applyOne(const EditorCommand& command) {
  if (IsElementMutationCommand(command.kind)) {
    applyElementMutation(command);
    return;
  }
  switch (command.kind) {
    case EditorCommand::Kind::ReplaceDocument: applyReplaceDocument(command); break;
    case EditorCommand::Kind::ReplaceElements: applyReplacementBatch(command); break;
    case EditorCommand::Kind::PasteShapes: applyPasteShapes(command); break;
    case EditorCommand::Kind::InsertText: applyInsertText(command); break;
    case EditorCommand::Kind::SetTextContent: applySetTextContent(command); break;
    case EditorCommand::Kind::SettleTransform: applySettleTransform(command); break;
    case EditorCommand::Kind::ApplyUndoStep: applyUndoStep(command); break;
    default: break;
  }
}

}  // namespace donner::editor
