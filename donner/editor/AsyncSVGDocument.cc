#include "donner/editor/AsyncSVGDocument.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/editor/EditorParseOptions.h"
#include "donner/editor/LockState.h"
#include "donner/editor/ShapeClipboardCommands.h"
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

std::vector<xml::XMLSourceDelta> ConvertByteDeltas(
    const std::vector<svg::source::SourceByteDelta>& deltas) {
  std::vector<xml::XMLSourceDelta> out;
  out.reserve(deltas.size());
  for (const svg::source::SourceByteDelta& delta : deltas) {
    out.push_back(xml::XMLSourceDelta{
        .offset = delta.start,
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
      if (!xml::XMLNode::TryCast(element.entityHandle()).has_value()) {
        if (needed == remaining) {
          return true;
        }
        ++needed;
      }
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
  switch (command.kind) {
    case EditorCommand::Kind::SetAttribute:
    case EditorCommand::Kind::RemoveAttribute:
    case EditorCommand::Kind::SetTextContent: return command.element.has_value();

    case EditorCommand::Kind::SetTransform:
    case EditorCommand::Kind::ReplaceDocument:
    case EditorCommand::Kind::InsertElement:
    case EditorCommand::Kind::ReplaceElements:
    case EditorCommand::Kind::DeleteElement:
    case EditorCommand::Kind::PasteShapes:
    case EditorCommand::Kind::InsertText: return false;
  }
  return false;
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

void AsyncSVGDocument::drainSourceViewDeltas() {
  if (!sourceView_.has_value()) {
    return;
  }
  const std::vector<xml::XMLSourceDelta> converted =
      ConvertByteDeltas(sourceView_->takePendingByteDeltas());
  lastFlushResult_.sourceDeltas.insert(lastFlushResult_.sourceDeltas.end(), converted.begin(),
                                       converted.end());
}

void AsyncSVGDocument::setDocument(svg::source::SourceView sourceView) {
  sourceView_.emplace(std::move(sourceView));
  queue_.clear();
  unmirroredSourceDeltas_.clear();
  unmirroredSourceDeltasOverflowed_ = false;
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
  lastFlushResult_.onlyTransformCommands &= cmd.kind == EditorCommand::Kind::SetTransform;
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
  publishParseDiagnostics(
      {}, sourceView_->hasDrafts() ? sourceView_->latestDiagnostic() : result.diagnostic);

  if (result.applied || editResult.keptAsDraft) {
    frameVersion_.fetch_add(1, std::memory_order_release);
    ++nonTransformRevision_;
  }

  return result;
}

void AsyncSVGDocument::discardRefusedEditDiagnostic() {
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

namespace {

struct ResolvedTextSpanEdit {
  std::size_t docStart = 0;
  std::size_t docEnd = 0;
  std::string replacement;
};

std::optional<SourceRange> ResolveSpanTargetRange(const svg::source::SourceView& sourceView,
                                                  const std::optional<SourceRange>& elementRange,
                                                  const std::vector<xml::XMLNode>& xmlChildren,
                                                  const EditorCommand::TextSpanEdit& edit) {
  if (!edit.childIndex.has_value()) {
    return elementRange;
  }
  if (*edit.childIndex >= xmlChildren.size()) {
    return std::nullopt;
  }
  const xml::XMLNode& childNode = xmlChildren[*edit.childIndex];
  std::optional<SourceRange> range = sourceView.valueRange(childNode);
  return range.has_value() ? range : sourceView.nodeRange(childNode);
}

std::vector<ResolvedTextSpanEdit> ResolveTextSpanEdits(
    const svg::source::SourceView& sourceView, svg::SVGElement textElement,
    std::span<const EditorCommand::TextSpanEdit> edits) {
  std::vector<xml::XMLNode> xmlChildren;
  if (const std::optional<xml::XMLNode> parentXml =
          xml::XMLNode::TryCast(textElement.entityHandle());
      parentXml.has_value()) {
    for (std::optional<xml::XMLNode> child = parentXml->firstChild(); child.has_value();
         child = child->nextSibling()) {
      xmlChildren.push_back(*child);
    }
  }
  std::vector<ResolvedTextSpanEdit> resolved;
  resolved.reserve(edits.size());
  const std::optional<SourceRange> elementRange = sourceView.valueRange(textElement);
  for (const EditorCommand::TextSpanEdit& edit : edits) {
    const std::optional<SourceRange> range =
        ResolveSpanTargetRange(sourceView, elementRange, xmlChildren, edit);
    if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
      return {};
    }
    const std::size_t base = *range->start.offset;
    const std::size_t length = *range->end.offset - base;
    if (edit.startOffset > edit.endOffset || edit.endOffset > length) {
      return {};
    }
    resolved.push_back(ResolvedTextSpanEdit{
        .docStart = base + edit.startOffset,
        .docEnd = base + edit.endOffset,
        .replacement = edit.replacement,
    });
  }
  return resolved;
}

}  // namespace

void AsyncSVGDocument::applySetTextContent(const EditorCommand& command) {
  if (!command.element.has_value() || !sourceView_.has_value()) {
    return;
  }
  [[maybe_unused]] svg::DocumentWriteAccess access = sourceView_->document().writeAccess();
  svg::SVGElement textElement = *command.element;
  if (!command.textSpanEdits.empty()) {
    std::vector<ResolvedTextSpanEdit> resolved =
        ResolveTextSpanEdits(*sourceView_, textElement, command.textSpanEdits);
    if (!resolved.empty()) {
      std::sort(resolved.begin(), resolved.end(),
                [](const ResolvedTextSpanEdit& a, const ResolvedTextSpanEdit& b) {
                  return a.docStart > b.docStart;
                });
      for (const ResolvedTextSpanEdit& edit : resolved) {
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

void AsyncSVGDocument::applyOne(const EditorCommand& command) {
  switch (command.kind) {
    case EditorCommand::Kind::SetTransform:
    case EditorCommand::Kind::SetAttribute:
    case EditorCommand::Kind::RemoveAttribute:
    case EditorCommand::Kind::InsertElement:
    case EditorCommand::Kind::DeleteElement: applyElementMutation(command); break;
    case EditorCommand::Kind::ReplaceDocument: applyReplaceDocument(command); break;
    case EditorCommand::Kind::ReplaceElements: applyReplacementBatch(command); break;
    case EditorCommand::Kind::PasteShapes: applyPasteShapes(command); break;
    case EditorCommand::Kind::InsertText: applyInsertText(command); break;
    case EditorCommand::Kind::SetTextContent: applySetTextContent(command); break;
  }
}

}  // namespace donner::editor
