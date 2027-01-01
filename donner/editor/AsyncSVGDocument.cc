#include "donner/editor/AsyncSVGDocument.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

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
#include "donner/svg/internal/AnimationSchedule.h"
#include "donner/svg/internal/DocumentUrl.h"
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

svg::source::SourceView AttachOrFallback(svg::SVGDocument document,
                                         std::optional<ParseDiagnostic>* attachError) {
  auto attached = svg::source::SourceView::Attach(document, EditorSourceViewOptions());
  if (attached.has_value()) {
    return std::move(*attached);
  }
  if (attachError != nullptr) {
    *attachError = ParseDiagnostic::Error(attached.error().message, FileOffset::Offset(0));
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

/// Whether each original of \p command can be removed after its replacement is staged. Checks every
/// condition that removal depends on, so that no removal is refused halfway.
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
  // INVARIANT: Refuse an original inside another original. Removing the ancestor moves the source
  // range of the nested one.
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

/// Take the changes of \p view that also change the pane. The others are of text that the pane had
/// already when the document accepted it, so neither the pane nor the undo history gets them.
std::vector<svg::source::SourceByteDelta> TakePaneDeltas(svg::source::SourceView& view,
                                                         bool* overflowed) {
  std::vector<svg::source::SourceByteDelta> deltas = view.takePendingByteDeltas(overflowed);
  std::erase_if(deltas,
                [](const svg::source::SourceByteDelta& delta) { return !delta.changesPane; });
  return deltas;
}

struct ReplacementBatchEdits {
  bool failed = false;
  bool sourceRestored = false;
  bool overflowed = false;
  std::optional<ParseDiagnostic> failure;
  std::vector<svg::source::SourceByteDelta> sourceDeltas;
  std::vector<UndoTextChange> undoChanges;
};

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

void AppendConvertedDeltas(ReplacementBatchEdits& edits,
                           const std::vector<svg::source::SourceByteDelta>& deltas,
                           bool overflowed = false) {
  if (overflowed) {
    edits.overflowed = true;
  }
  for (const svg::source::SourceByteDelta& delta : deltas) {
    edits.undoChanges.push_back(UndoTextChange{
        .offset = delta.paneStart,
        .oldBytes = delta.oldText,
        .newBytes = delta.newText,
    });
  }
  edits.sourceDeltas.insert(edits.sourceDeltas.end(), deltas.begin(), deltas.end());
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
  // INVARIANT: Hold write access for the whole batch, or a reader can see a partial one. Nested DOM
  // setters reuse this access.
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
  bool overflowed = false;
  const std::vector<svg::source::SourceByteDelta> deltas = TakePaneDeltas(sourceView, &overflowed);
  AppendConvertedDeltas(edits, deltas, overflowed);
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

/// The edit of the accepted text that makes all of \p edits, or `std::nullopt` if one of them does
/// not fit into the text of \p textElement or overlaps another one.
std::optional<ResolvedSpanEdit> ResolveTextSpanEdits(
    const svg::source::SourceView& sourceView, const svg::SVGElement& textElement,
    std::vector<EditorCommand::TextSpanEdit> edits) {
  const std::optional<SourceRange> targetRange = sourceView.valueRange(textElement);
  if (!targetRange.has_value() || !targetRange->start.offset.has_value() ||
      !targetRange->end.offset.has_value()) {
    return std::nullopt;
  }
  const std::size_t base = *targetRange->start.offset;
  const std::string_view text =
      sourceView.sourceText().substr(base, *targetRange->end.offset - base);
  std::ranges::sort(edits, {}, &EditorCommand::TextSpanEdit::startOffset);
  ResolvedSpanEdit resolved{.docStart = base + edits.front().startOffset};
  std::size_t cursor = edits.front().startOffset;
  for (const EditorCommand::TextSpanEdit& edit : edits) {
    if (edit.startOffset < cursor || edit.startOffset > edit.endOffset ||
        edit.endOffset > text.size()) {
      return std::nullopt;
    }
    resolved.replacement.append(text.substr(cursor, edit.startOffset - cursor));
    resolved.replacement.append(edit.replacement);
    cursor = edit.endOffset;
  }
  resolved.docEnd = base + cursor;
  return resolved;
}

/// Change the accepted text. Broken text of the source pane stays as it is.
///
/// @return The error, if nothing changed.
std::optional<ParseDiagnostic> ApplySpanEdit(svg::source::SourceView& sourceView,
                                             const ResolvedSpanEdit& edit) {
  if (sourceView.drafts().overlaps(edit.docStart, edit.docEnd)) {
    return ParseDiagnostic::Error(
        "The text to change is part of text that is not valid",
        FileOffset::Offset(sourceView.documentToPaneOffset(edit.docStart)));
  }
  const svg::source::SourceEditResult result =
      sourceView.applyAcceptedDocumentEdit(edit.docStart, edit.docEnd, edit.replacement);
  return result.accepted ? std::nullopt : result.diagnostic;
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
  bool overflowed = false;
  std::vector<svg::source::SourceByteDelta> raw = TakePaneDeltas(*sourceView_, &overflowed);
  if (overflowed) {
    lastFlushResult_.forceWholeSourceMirror = true;
    unmirroredSourceDeltasOverflowed_ = true;
  }
  if (recordUndoChanges) {
    for (const svg::source::SourceByteDelta& delta : raw) {
      lastFlushResult_.undoChanges.push_back(UndoTextChange{
          .offset = delta.paneStart,
          .oldBytes = delta.oldText,
          .newBytes = delta.newText,
      });
    }
  }
  addSourceDeltasOfCommand(std::move(raw));
}

void AsyncSVGDocument::documentReplaced() {
  frameVersion_.fetch_add(1, std::memory_order_release);
  documentGeneration_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
}

void AsyncSVGDocument::startPreview() {
  endPreview();
  if (!sourceView_.has_value()) {
    return;
  }
  ParseWarningSink sink;
  auto result = parsePreviewCopy(sink);
  notePreviewScriptErrors(sink.warnings());
  if (result.hasError() || result.result().handle()->scriptHost() == nullptr) {
    return;
  }
  svg::SVGDocument copy = std::move(result.result());
  copy.setThreadingMode(sourceView_->document().threadingMode());
  if (const std::optional<Vector2i> canvasSize = sourceView_->document().canvasSizeOverride()) {
    copy.setCanvasSize(canvasSize->x, canvasSize->y);
  }
  preview_.emplace(ScriptPreview{copy, svg::DonnerController(copy)});
  documentReplaced();
}

void AsyncSVGDocument::notePreviewScriptErrors(std::span<const ParseDiagnostic> diagnostics) {
  const auto stoppedScripts = [](const ParseDiagnostic& diagnostic) {
    return diagnostic.kind == DiagnosticKind::ScriptsStopped ||
           diagnostic.kind == DiagnosticKind::ScriptLowStack;
  };
  for (const ParseDiagnostic& diagnostic : diagnostics) {
    if (previewScriptError_ && stoppedScripts(*previewScriptError_)) {
      return;
    }
    if (diagnostic.kind == DiagnosticKind::ScriptError || stoppedScripts(diagnostic)) {
      previewScriptError_ = diagnostic;
    }
  }
}

void AsyncSVGDocument::endPreview() {
  previewScriptError_.reset();
  if (preview_) {
    preview_.reset();
    documentReplaced();
  }
}

svg::DonnerController::PointerEventResult AsyncSVGDocument::dispatchPreviewPointer(
    svg::DonnerController::PointerAction action, const Vector2d& point,
    const svg::DonnerController::PointerInput& input,
    const std::optional<svg::DonnerController::PointerTarget>& target) {
  const std::uint64_t revision = preview_->document.handle()->revision();
  auto result = preview_->controller.dispatchPointerEvent(action, point, input, target);
  notePreviewScriptErrors(preview_->document.takeScriptDiagnostics());
  if (preview_->document.handle()->revision() != revision) {
    frameVersion_.fetch_add(1, std::memory_order_release);
    ++nonTransformRevision_;
  }
  return result;
}

void AsyncSVGDocument::setDocument(svg::source::SourceView sourceView) {
  preview_.reset();
  previewScriptError_.reset();
  sourceView_.emplace(std::move(sourceView));
  queue_.clear();
  unmirroredSourceDeltas_.clear();
  unmirroredSourceDeltaCount_ = 0;
  unmirroredSourceDeltaBytes_ = 0;
  unmirroredSourceDeltasOverflowed_ = false;
  lastEditExceededLimit_ = false;
  lastSourceEditFailureReason_ = svg::source::SourceEditFailureReason::None;
  lastSourceEditKeptAsDraft_ = false;
  publishParseDiagnostics({}, std::nullopt);
  documentReplaced();
}

void AsyncSVGDocument::setDocument(svg::SVGDocument document) {
  std::optional<ParseDiagnostic> attachError;
  setDocument(AttachOrFallback(std::move(document), &attachError));
  if (attachError.has_value()) {
    publishParseDiagnostics({}, std::move(attachError));
  }
}

void AsyncSVGDocument::addSourceDeltasOfCommand(SourceDeltasOfCommand sourceDeltas) {
  lastFlushResult_.sourceDeltas.insert(lastFlushResult_.sourceDeltas.end(), sourceDeltas.begin(),
                                       sourceDeltas.end());
  if (unmirroredSourceDeltasOverflowed_ || sourceDeltas.empty()) {
    return;
  }

  unmirroredSourceDeltaCount_ += sourceDeltas.size();
  for (const svg::source::SourceByteDelta& delta : sourceDeltas) {
    unmirroredSourceDeltaBytes_ += delta.oldText.size() + delta.newText.size();
  }
  if (unmirroredSourceDeltaCount_ > kMaxUnmirroredSourceDeltas ||
      unmirroredSourceDeltaBytes_ > kMaxUnmirroredSourceDeltaBytes) {
    unmirroredSourceDeltas_.clear();
    unmirroredSourceDeltas_.shrink_to_fit();
    unmirroredSourceDeltaCount_ = 0;
    unmirroredSourceDeltaBytes_ = 0;
    unmirroredSourceDeltasOverflowed_ = true;
    return;
  }

  unmirroredSourceDeltas_.push_back(std::move(sourceDeltas));
}

bool AsyncSVGDocument::flushFrame(const std::function<void(std::uint64_t position)>& onSplit) {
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
  };
  const std::optional<ParseDiagnostic> diagnosticBefore =
      sourceView_.has_value() ? sourceView_->latestDiagnostic() : std::nullopt;
  applyQueuedCommands(queueFlush, onSplit);

  publishMovedDiagnostic(diagnosticBefore);

  if (!lastFlushResult_.appliedCommands) {
    std::string pasteError = std::move(lastFlushResult_.pasteError);
    lastFlushResult_ = {};
    lastFlushResult_.pasteError = std::move(pasteError);
    return false;
  }
  if (!lastFlushResult_.onlyTransformCommands) {
    ++nonTransformRevision_;
  }
  frameVersion_.fetch_add(1, std::memory_order_release);
  return true;
}

void AsyncSVGDocument::applyQueuedCommands(
    CommandQueue::FlushResult& flush, const std::function<void(std::uint64_t position)>& onSplit) {
  const std::span<EditorCommand> commands(flush.effectiveCommands);
  auto split = flush.splits.begin();
  for (std::size_t i = 0; i < commands.size(); ++i) {
    for (; split != flush.splits.end() && split->commandIndex <= i; ++split) {
      if (onSplit) {
        onSplit(split->position);
      }
    }
    // INVARIANT: End a batch at the next split. The elements behind it belong to another undo step.
    const std::size_t end = split != flush.splits.end() ? split->commandIndex : commands.size();
    if (const std::size_t batchCount = countContiguousDeleteBatch(commands.subspan(i, end - i));
        batchCount >= 2) {
      applyDeleteBatch(commands.subspan(i, batchCount));
      i += batchCount - 1;
      continue;
    }
    if (applyQueuedCommand(commands[i])) {
      break;
    }
  }
}

void AsyncSVGDocument::publishMovedDiagnostic(const std::optional<ParseDiagnostic>& before) {
  if (!before.has_value() || !sourceView_.has_value() || lastParseError_ != before) {
    return;
  }
  if (std::optional<ParseDiagnostic> now = sourceView_->latestDiagnostic(); now != before) {
    publishParseDiagnostics({}, std::move(now));
  }
}

bool AsyncSVGDocument::applyQueuedCommand(EditorCommand& command) {
  if (DeferredCommandIsLocked(command)) {
    return false;
  }
  // INVARIANT: Do not record a replacement batch or a paste here. Either can be refused without a
  // change to the document.
  if (command.kind != EditorCommand::Kind::ReplaceElements &&
      command.kind != EditorCommand::Kind::PasteShapes) {
    recordAppliedCommand(command);
  }
  applyOne(command);
  if (lastFlushResult_.rolledBackReplacementBatch) {
    // INVARIANT: Stop here. The rollback can replace elements that later commands refer to.
    return true;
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

void AsyncSVGDocument::applyDeleteBatch(std::span<EditorCommand> run) {
  std::vector<svg::SVGElement> elements;
  elements.reserve(run.size());
  for (EditorCommand& command : run) {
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

bool AsyncSVGDocument::setDocumentUrl(std::string_view url) {
  documentUrl_ = RcString(url);
  documentUrlPending_ = true;
  return applyPendingDocumentUrl();
}

bool AsyncSVGDocument::applyPendingDocumentUrl() {
  if (!documentUrlPending_ || !sourceView_.has_value()) {
    return false;
  }
  svg::SVGDocument& document = sourceView_->document();
  const auto access = document.tryWriteAccess();
  if (!access.has_value()) {
    return false;
  }
  documentUrlPending_ = false;
  if (!svg::internal::SetDocumentUrl(document, documentUrl_)) {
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
  const auto access = presentedDocument().tryWriteAccess();
  if (!access.has_value()) {
    return false;
  }
  presentedDocument().restartAnimations();
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

std::optional<AsyncSVGDocument::PreviewRange> AsyncSVGDocument::previewRange() {
  if (!sourceView_.has_value()) {
    return std::nullopt;
  }
  const auto access = presentedDocument().tryWriteAccess();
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
  AnimationFrameSchedule schedule;
  {
    const auto access = presentedDocument().tryWriteAccess();
    if (!access.has_value()) {
      return {};
    }
    schedule = {.available = true,
                .currentTime = presentedDocument().currentTime(),
                .nextFrameTime = svg::internal::NextAnimationFrameTime(access->registry())};
  }
  if (const std::optional<double> scriptTime = presentedDocument().nextScriptTime()) {
    schedule.nextFrameTime = std::min(schedule.nextFrameTime.value_or(*scriptTime), *scriptTime);
  }
  if (preview_) {
    notePreviewScriptErrors(preview_->document.takeScriptDiagnostics());
  }
  return schedule;
}

bool AsyncSVGDocument::setAnimationTime(double seconds) {
  if (!sourceView_.has_value() || !std::isfinite(seconds)) {
    return false;
  }
  {
    const auto access = presentedDocument().tryWriteAccess();
    if (!access.has_value() || presentedDocument().currentTime() == seconds) {
      return false;
    }
    if (!preview_) {
      sourceView_->document().setTime(seconds);
    }
  }
  if (preview_) {
    // INVARIANT: Scripts do not run while the thread holds access to their document.
    preview_->document.setTime(seconds);
    notePreviewScriptErrors(preview_->document.takeScriptDiagnostics());
  }
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

bool AsyncSVGDocument::refreshFontResources() {
  if (!sourceView_.has_value()) {
    return false;
  }
  const bool documentChanged = sourceView_->document().refreshFontResources();
  const bool copyChanged = preview_ && preview_->document.refreshFontResources();
  if (!documentChanged && !copyChanged) {
    return false;
  }
  ++fontResourceRevision_;
  frameVersion_.fetch_add(1, std::memory_order_release);
  ++nonTransformRevision_;
  return true;
}

xml::ApplySourceEditResult AsyncSVGDocument::applySourceEdit(const svg::source::SourceEdit& edit) {
  xml::ApplySourceEditResult result;
  if (!sourceView_.has_value()) {
    result.diagnostic = ParseDiagnostic::Error("Cannot apply source edit without a loaded document",
                                               FileOffset::Offset(edit.start));
    publishParseDiagnostics({}, result.diagnostic);
    return result;
  }

  const std::uint64_t versionBefore = sourceView_->sourceVersion();
  const svg::source::SourceEditResult editResult = sourceView_->applyEdit(edit);
  result.applied = editResult.accepted;
  result.limitExceeded = editResult.limitExceeded;
  result.diagnostic = editResult.diagnostic;
  lastSourceEditFailureReason_ = editResult.failureReason;
  lastSourceEditKeptAsDraft_ = editResult.keptAsDraft;
  bool overflowed = false;
  result.sourceDeltas = ConvertByteDeltas(TakePaneDeltas(*sourceView_, &overflowed));
  if (overflowed) {
    unmirroredSourceDeltasOverflowed_ = true;
    lastFlushResult_.forceWholeSourceMirror = true;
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

  // INVARIANT: Look at the version too. An edit that stays a draft can make room for another draft,
  // which changes the document.
  if (result.applied || sourceView_->sourceVersion() != versionBefore) {
    frameVersion_.fetch_add(1, std::memory_order_release);
    ++nonTransformRevision_;
  }

  return result;
}

bool AsyncSVGDocument::retryDrafts() {
  if (!sourceView_.has_value()) {
    return false;
  }
  const bool accepted = sourceView_->retryDrafts() > 0;
  // INVARIANT: Drop these deltas. The source pane shows the text of the drafts already.
  (void)sourceView_->takePendingByteDeltas();
  lastEditExceededLimit_ = sourceView_->hasLimitError();
  lastSourceEditKeptAsDraft_ = sourceView_->hasDrafts();
  publishParseDiagnostics({}, sourceView_->latestDiagnostic());
  if (accepted) {
    frameVersion_.fetch_add(1, std::memory_order_release);
    ++nonTransformRevision_;
  }
  return accepted;
}

void AsyncSVGDocument::discardRefusedEditDiagnostic() {
  lastEditExceededLimit_ = false;
  lastSourceEditFailureReason_ = svg::source::SourceEditFailureReason::None;
  lastSourceEditKeptAsDraft_ = false;
  if (sourceView_.has_value()) {
    sourceView_->clearLimitDrafts();
    publishParseDiagnostics({}, sourceView_->latestDiagnostic());
  }
}

ParseResult<std::string> AsyncSVGDocument::encodeSource(std::string_view sourceText) const {
  return xml::XMLParser::EncodeSource(sourceText, sourceView_.has_value()
                                                      ? sourceView_->sourceEncoding()
                                                      : xml::XMLSourceEncoding::Utf8);
}

ParseResult<svg::SVGDocument> AsyncSVGDocument::parsePreviewCopy(ParseWarningSink& sink) const {
  const std::string_view sourceText = sourceView_->sourceText();
  std::string encoded;
  if (sourceView_->sourceEncoding() != xml::XMLSourceEncoding::Utf8) {
    ParseResult<std::string> bytes = encodeSource(sourceText);
    if (bytes.hasError()) {
      return std::move(bytes.error());
    }
    encoded = std::move(bytes.result());
  }
  svg::SVGDocument::Settings settings;
  settings.documentUrl = documentUrl_;
  return svg::parser::SVGParser::ParseSVG(encoded.empty() ? sourceText : encoded, sink,
                                          PreviewCopyParseOptions(previewScriptLimits_),
                                          std::move(settings));
}

ParseResult<svg::source::SourceView> AsyncSVGDocument::openBytes(std::string_view svgBytes,
                                                                 ParseWarningSink& sink) const {
  svg::SVGDocument::Settings settings;
  settings.documentUrl = documentUrl_;
  return svg::source::SourceView::Open(svgBytes, sink, EditorSourceViewOptions(),
                                       std::move(settings));
}

ParseResult<svg::source::SourceView> AsyncSVGDocument::openSourceText(
    std::string_view sourceText, ParseWarningSink& sink) const {
  if (!sourceView_.has_value() || sourceView_->sourceEncoding() == xml::XMLSourceEncoding::Utf8) {
    return openBytes(sourceText, sink);
  }
  const ParseResult<std::string> bytes = encodeSource(sourceText);
  if (bytes.hasError()) {
    return bytes.error();
  }
  return openBytes(bytes.result(), sink);
}

bool AsyncSVGDocument::loadFromString(std::string_view svgBytes) {
  ParseWarningSink sink;
  auto result = openBytes(svgBytes, sink);
  if (result.hasError()) {
    // INVARIANT: Keep the existing document and its frame version, so that the user can go on
    // editing. The source pane shows the diagnostic.
    publishParseDiagnostics(CopyWarnings(sink), std::move(result.error()));
    return false;
  }
  setDocument(std::move(result.result()));
  publishParseDiagnostics(CopyWarnings(sink), std::nullopt);
  return true;
}

std::vector<svg::source::SourceEdit> AsyncSVGDocument::editsToSourceText() const {
  std::vector<svg::source::SourceEdit> edits;
  if (!sourceView_.has_value()) {
    return edits;
  }
  const std::string_view source = sourceView_->sourceText();
  std::size_t sourceEnd = 0;
  std::size_t paneEnd = 0;
  for (const svg::source::SourceDraft& draft : sourceView_->drafts().entries()) {
    const std::size_t paneStart = paneEnd + (draft.start - sourceEnd);
    sourceEnd = draft.end;
    paneEnd = paneStart + draft.text.size();
    edits.push_back(svg::source::SourceEdit{
        .start = paneStart,
        .end = paneEnd,
        .replacement = std::string(source.substr(draft.start, draft.end - draft.start)),
    });
  }
  return edits;
}

std::optional<ParseDiagnostic> AsyncSVGDocument::loadPaneText(
    std::string_view paneText, std::span<const svg::source::SourceEdit> editsToSourceText) {
  // INVARIANT: Go from the end to the start, because the offsets are in the pane text.
  std::string source(paneText);
  for (auto edit = editsToSourceText.rbegin(); edit != editsToSourceText.rend(); ++edit) {
    source.replace(edit->start, edit->end - edit->start, edit->replacement);
  }
  ParseWarningSink sink;
  ParseResult<svg::source::SourceView> opened = openSourceText(source, sink);
  if (opened.hasError()) {
    return std::move(opened.error());
  }
  svg::source::SourceView view = std::move(opened).result();

  // INVARIANT: Go from the start to the end. Then the text in front of an edit is the pane text
  // already, so the offsets fit again.
  for (const svg::source::SourceEdit& edit : editsToSourceText) {
    (void)view.applyEdit(svg::source::SourceEdit{
        .start = edit.start,
        .end = edit.start + edit.replacement.size(),
        .replacement = std::string(paneText.substr(edit.start, edit.end - edit.start)),
        .deferDraftRetry = true,
    });
  }
  (void)view.retryDrafts();
  if (view.paneText() != paneText) {
    return ParseDiagnostic::Error("The text that is not valid cannot be restored",
                                  FileOffset::Offset(0));
  }
  // INVARIANT: Drop these deltas. The source pane gets the whole text.
  (void)view.takePendingByteDeltas();

  setDocument(std::move(view));
  lastSourceEditKeptAsDraft_ = sourceView_->hasDrafts();
  publishParseDiagnostics(hasDrafts() ? std::vector<ParseDiagnostic>() : CopyWarnings(sink),
                          sourceView_->latestDiagnostic());
  return std::nullopt;
}

/// The smallest edit that changes \p currentPane to \p targetPane, byte for byte.
svg::source::SourceEdit ComputeMinimalPaneFallbackEdit(std::string_view currentPane,
                                                       std::string_view targetPane, bool* isNoOp) {
  std::size_t prefix = 0;
  const std::size_t commonLimit = std::min(currentPane.size(), targetPane.size());
  while (prefix < commonLimit && currentPane[prefix] == targetPane[prefix]) {
    ++prefix;
  }
  std::size_t oldEnd = currentPane.size();
  std::size_t newEnd = targetPane.size();
  while (oldEnd > prefix && newEnd > prefix && currentPane[oldEnd - 1] == targetPane[newEnd - 1]) {
    --oldEnd;
    --newEnd;
  }
  *isNoOp = (prefix == oldEnd && prefix == newEnd);
  return svg::source::SourceEdit{
      .start = prefix,
      .end = oldEnd,
      .replacement = std::string(targetPane.substr(prefix, newEnd - prefix)),
  };
}

void AsyncSVGDocument::applyReplacementBatch(const EditorCommand& command) {
  if (command.replacements.empty() || !sourceView_.has_value()) {
    return;
  }

  const std::string sourceBefore(sourceView_->sourceText());
  const std::string paneBefore = sourceView_->paneText();
  const bool priorApplied = lastFlushResult_.appliedCommands;
  ReplacementBatchEdits edits = ApplyReplacementBatchEdits(*sourceView_, command, sourceBefore);
  if (!edits.failed) {
    if (edits.overflowed) {
      lastFlushResult_.forceWholeSourceMirror = true;
      unmirroredSourceDeltasOverflowed_ = true;
    }
    addSourceDeltasOfCommand(std::move(edits.sourceDeltas));
    lastFlushResult_.undoChanges.insert(lastFlushResult_.undoChanges.end(),
                                        edits.undoChanges.begin(), edits.undoChanges.end());
    recordAppliedCommand(command);
    lastFlushResult_.removedElements = true;
    return;
  }

  if (!edits.sourceRestored) {
    // INVARIANT: A refused batch changes no text. If the text is different anyway, go back to
    // paneBefore, which has the earlier edits of this flush.
    bool isNoOp = false;
    const svg::source::SourceEdit rollback =
        ComputeMinimalPaneFallbackEdit(sourceView_->paneText(), paneBefore, &isNoOp);
    if (!isNoOp) {
      (void)applySourceEdit(rollback);
    }
    recordAppliedCommand(command);
    lastFlushResult_.forceWholeSourceMirror = true;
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
  lastFlushResult_.pastedElements = std::move(pasteResult.pastedElements);
}

void AsyncSVGDocument::applyReplaceDocument(const EditorCommand& command) {
  ParseWarningSink sink;
  auto result = openSourceText(command.bytes, sink);
  if (!result.hasError()) {
    setDocument(std::move(result).result());
    publishParseDiagnostics(CopyWarnings(sink), std::nullopt);
    return;
  }
  lastEditExceededLimit_ = sourceView_.has_value() && sourceView_->hasLimitError();
  publishParseDiagnostics(CopyWarnings(sink), std::move(result.error()));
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
    // INVARIANT: Change only the transient layout transform. A drag sends one of these for each
    // frame, and the source gets the final attribute once, after the drag.
    svg::internal::SetTransientElementTransform(element, command.transform);
    return;
  }
  if (command.kind == EditorCommand::Kind::SetAttribute) {
    if (const Expected<void, DomError> set = element.setAttribute(
            xml::XMLQualifiedNameRef(std::string_view(command.attributeNamespacePrefix),
                                     std::string_view(command.attributeName)),
            command.attributeValue);
        !set.has_value()) {
      publishParseDiagnostics({},
                              ParseDiagnostic::Error(set.error().message, FileOffset::Offset(0)));
    }
  } else if (command.kind == EditorCommand::Kind::RemoveAttribute) {
    element.removeAttribute(xml::XMLQualifiedNameRef(command.attributeName));
  } else if (command.kind == EditorCommand::Kind::InsertElement &&
             command.parentElement.has_value()) {
    if (std::optional<ParseDiagnostic> diag = InsertElementAndProjectIfDetached(
            sourceView_->document(), *command.parentElement, element, command.referenceElement);
        diag.has_value()) {
      const std::size_t start = diag->range.start.offset.value_or(0);
      const std::size_t length = std::max(diag->range.end.offset.value_or(start), start) - start;
      const std::size_t paneStart = sourceView_->documentToPaneOffset(start);
      diag->range =
          SourceRange{FileOffset::Offset(paneStart), FileOffset::Offset(paneStart + length)};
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
    if (const std::optional<ResolvedSpanEdit> resolved =
            ResolveTextSpanEdits(*sourceView_, textElement, command.textSpanEdits)) {
      if (std::optional<ParseDiagnostic> error = ApplySpanEdit(*sourceView_, *resolved)) {
        publishParseDiagnostics({}, std::move(error));
      }
      drainSourceViewDeltas();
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

namespace {

struct PaneDraftGap {
  std::size_t start = 0;
  std::size_t end = 0;
};

std::vector<PaneDraftGap> BuildCleanPaneGaps(const svg::source::SourceView& view,
                                             std::size_t paneSize) {
  std::vector<PaneDraftGap> gaps;
  std::size_t paneCursor = 0;
  std::size_t docCursor = 0;
  for (const svg::source::SourceDraft& draft : view.drafts().entries()) {
    const std::size_t cleanLen = draft.start > docCursor ? draft.start - docCursor : 0;
    if (cleanLen > 0) {
      gaps.push_back(PaneDraftGap{paneCursor, paneCursor + cleanLen});
    }
    paneCursor += cleanLen + draft.text.size();
    docCursor = draft.end;
  }
  if (paneCursor < paneSize) {
    gaps.push_back(PaneDraftGap{paneCursor, paneSize});
  }
  return gaps;
}

std::optional<std::size_t> FindGapIndex(const std::vector<PaneDraftGap>& gaps, std::size_t offset,
                                        std::size_t end) {
  for (std::size_t i = 0; i < gaps.size(); ++i) {
    if (offset >= gaps[i].start && end <= gaps[i].end) {
      return i;
    }
  }
  return std::nullopt;
}

void ShiftGaps(std::vector<PaneDraftGap>& gaps, std::size_t fromIndex, std::ptrdiff_t delta) {
  gaps[fromIndex].end =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(gaps[fromIndex].end) + delta);
  for (std::size_t i = fromIndex + 1; i < gaps.size(); ++i) {
    gaps[i].start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(gaps[i].start) + delta);
    gaps[i].end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(gaps[i].end) + delta);
  }
}

bool ApplyCleanNoDraftUndoChanges(svg::source::SourceView& view, const UndoStep& step,
                                  const std::string& originalPane,
                                  std::optional<ParseDiagnostic>* outError) {
  std::string workingPane = originalPane;
  for (const UndoTextChange& change : step.changes) {
    if (!PaneMatchesOldBytes(workingPane, change)) {
      *outError = ParseDiagnostic::Warning("Undo step did not match current source",
                                           FileOffset::Offset(change.offset));
      return false;
    }
    workingPane.replace(change.offset, change.oldBytes.size(), change.newBytes);
  }
  bool isNoOp = false;
  svg::source::SourceEdit singleEdit =
      ComputeMinimalPaneFallbackEdit(originalPane, workingPane, &isNoOp);
  if (isNoOp) {
    return true;
  }
  const svg::source::SourceEditResult editResult = view.applyEdit(singleEdit);
  if (editResult.refused) {
    *outError = editResult.diagnostic;
    return false;
  }
  return true;
}

bool ApplySingleUndoChangeOutsideGap(svg::source::SourceView& view, const UndoTextChange& first,
                                     std::string& workingPane, std::vector<PaneDraftGap>& gaps,
                                     std::vector<UndoTextChange>& applied,
                                     std::optional<ParseDiagnostic>* outError) {
  if (!PaneMatchesOldBytes(workingPane, first)) {
    RollbackAppliedUndoPrefix(view, applied, applied.size());
    *outError = ParseDiagnostic::Warning("Undo step did not match current source",
                                         FileOffset::Offset(first.offset));
    return false;
  }
  const svg::source::SourceEditResult editResult = view.applyEdit(svg::source::SourceEdit{
      .start = first.offset,
      .end = first.offset + first.oldBytes.size(),
      .replacement = first.newBytes,
  });
  if (editResult.refused) {
    RollbackAppliedUndoPrefix(view, applied, applied.size());
    *outError = editResult.diagnostic;
    return false;
  }
  workingPane.replace(first.offset, first.oldBytes.size(), first.newBytes);
  gaps = BuildCleanPaneGaps(view, workingPane.size());
  applied.push_back(first);
  return true;
}

UndoTextChange TrimMinimalGapUndoEdit(std::size_t gapStart, std::string_view oldGapBytes,
                                      std::string_view newGapBytes) {
  std::size_t prefix = 0;
  const std::size_t commonLimit = std::min(oldGapBytes.size(), newGapBytes.size());
  while (prefix < commonLimit && oldGapBytes[prefix] == newGapBytes[prefix]) {
    ++prefix;
  }
  std::size_t oldEnd = oldGapBytes.size();
  std::size_t newEnd = newGapBytes.size();
  while (oldEnd > prefix && newEnd > prefix && oldGapBytes[oldEnd - 1] == newGapBytes[newEnd - 1]) {
    --oldEnd;
    --newEnd;
  }
  return UndoTextChange{
      .offset = gapStart + prefix,
      .oldBytes = std::string(oldGapBytes.substr(prefix, oldEnd - prefix)),
      .newBytes = std::string(newGapBytes.substr(prefix, newEnd - prefix)),
  };
}

bool ApplyUndoChangesInGap(svg::source::SourceView& view, const UndoStep& step, std::size_t& i,
                           std::size_t gapIdx, std::string& workingPane,
                           std::vector<PaneDraftGap>& gaps, std::vector<UndoTextChange>& applied,
                           std::optional<ParseDiagnostic>* outError) {
  const std::string beforeGap = workingPane;
  const std::size_t gapStart = gaps[gapIdx].start;
  std::ptrdiff_t gapDelta = 0;
  while (i < step.changes.size()) {
    const UndoTextChange& change = step.changes[i];
    if (FindGapIndex(gaps, change.offset, change.offset + change.oldBytes.size()) != gapIdx) {
      break;
    }
    if (!PaneMatchesOldBytes(workingPane, change)) {
      RollbackAppliedUndoPrefix(view, applied, applied.size());
      *outError = ParseDiagnostic::Warning("Undo step did not match current source",
                                           FileOffset::Offset(change.offset));
      return false;
    }
    workingPane.replace(change.offset, change.oldBytes.size(), change.newBytes);
    const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(change.newBytes.size()) -
                             static_cast<std::ptrdiff_t>(change.oldBytes.size());
    gapDelta += d;
    ShiftGaps(gaps, gapIdx, d);
    ++i;
  }
  const std::size_t oldGapEnd =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(gaps[gapIdx].end) - gapDelta);
  const std::string_view oldGapBytes =
      std::string_view(beforeGap).substr(gapStart, oldGapEnd - gapStart);
  const std::string newGapBytes = workingPane.substr(gapStart, gaps[gapIdx].end - gapStart);
  if (oldGapBytes == newGapBytes) {
    return true;
  }
  const UndoTextChange trimmed = TrimMinimalGapUndoEdit(gapStart, oldGapBytes, newGapBytes);
  const svg::source::SourceEditResult editResult = view.applyEdit(svg::source::SourceEdit{
      .start = trimmed.offset,
      .end = trimmed.offset + trimmed.oldBytes.size(),
      .replacement = trimmed.newBytes,
  });
  if (editResult.refused) {
    RollbackAppliedUndoPrefix(view, applied, applied.size());
    *outError = editResult.diagnostic;
    return false;
  }
  applied.push_back(trimmed);
  return true;
}

bool ApplyDraftFreeUndoChanges(svg::source::SourceView& view, const UndoStep& step,
                               std::optional<ParseDiagnostic>* outError) {
  const std::string originalPane = view.paneText();
  if (!view.hasDrafts()) {
    return ApplyCleanNoDraftUndoChanges(view, step, originalPane, outError);
  }
  std::string workingPane = originalPane;
  std::vector<PaneDraftGap> gaps = BuildCleanPaneGaps(view, originalPane.size());
  std::vector<UndoTextChange> applied;
  for (std::size_t i = 0; i < step.changes.size();) {
    const UndoTextChange& first = step.changes[i];
    const std::optional<std::size_t> gapIdx =
        FindGapIndex(gaps, first.offset, first.offset + first.oldBytes.size());
    if (!gapIdx.has_value()) {
      if (!ApplySingleUndoChangeOutsideGap(view, first, workingPane, gaps, applied, outError)) {
        return false;
      }
      ++i;
      continue;
    }
    if (!ApplyUndoChangesInGap(view, step, i, *gapIdx, workingPane, gaps, applied, outError)) {
      return false;
    }
  }
  return true;
}

}  // namespace

void AsyncSVGDocument::applyUndoStep(const EditorCommand& command) {
  if (!command.undoStep.has_value() || !sourceView_.has_value()) {
    return;
  }
  const UndoStep& step = *command.undoStep;
  std::optional<ParseDiagnostic> error;
  if (!ApplyDraftFreeUndoChanges(*sourceView_, step, &error)) {
    drainSourceViewDeltas(/*recordUndoChanges=*/false);
    lastFlushResult_.undoStepFailed = true;
    publishParseDiagnostics({}, std::move(error));
    return;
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
