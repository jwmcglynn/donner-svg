/// @file
/// Fuzzer that opens arbitrary text with a SourceView and edits it from both sides, from the source
/// pane and through the DOM. After each step the view is compared with a separate model of its text
/// and with a new view of the same text.
///
/// Input:
/// - 4 bytes: the limits, see \ref ReadLimits.
/// - The document, up to \ref kDocumentEnd or the end of the input.
/// - Steps, each a byte that selects the kind followed by its parameters, see \ref
/// Session::runStep.
///   Offsets and lengths have the low byte first. A missing byte reads as 0.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/PackagedResourceTestProvider.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::source {
namespace {

using namespace std::string_view_literals;

/// Separates the document from the steps. Not valid UTF-8, so that it does not cut a document that
/// could be opened, except for some UTF-16 text.
constexpr std::string_view kDocumentEnd = "\xFE\x00\xFF\x00"sv;

// Limits of the work for one input.
constexpr std::size_t kMaxInputBytes = 4096;
constexpr std::size_t kMaxSteps = 32;
constexpr std::size_t kMaxComparedBytes = 128 * 1024;
constexpr std::size_t kMaxListedElements = 64;
constexpr std::size_t kMaxDetachedElements = 8;

/// Number of step kinds, see \ref Session::runStep.
constexpr std::size_t kStepKinds = 14;

constexpr std::array<std::string_view, 12> kAttributeNames = {
    "id",     "class",     "fill",  "style",     "width",      "d",
    "points", "transform", "xmlns", "xmlns:svg", "xlink:href", "xml:space",
};

constexpr std::array<std::string_view, 12> kTagNames = {
    "g", "rect", "path", "text", "tspan", "style", "title", "image", "use", "svg", "a", "unknown",
};

/// Reads the bytes of an input in order.
class ByteReader {
public:
  explicit ByteReader(std::string_view bytes) : bytes_(bytes) {}

  [[nodiscard]] bool empty() const { return bytes_.empty(); }

  std::size_t byte() {
    if (bytes_.empty()) {
      return 0;
    }
    const auto result = static_cast<unsigned char>(bytes_.front());
    bytes_.remove_prefix(1);
    return result;
  }

  std::size_t offset() {
    const std::size_t low = byte();
    return low | (byte() << 8);
  }

  /// A length byte and that many bytes.
  std::string text() {
    const std::size_t length = byte();
    const std::string_view result = bytes_.substr(0, length);
    bytes_.remove_prefix(result.size());
    return std::string(result);
  }

  /// One of \p names, or any text.
  template <std::size_t N>
  std::string name(const std::array<std::string_view, N>& names) {
    const std::size_t choice = byte();
    return choice < N ? std::string(names[choice]) : text();
  }

  /// All bytes in front of \ref kDocumentEnd.
  std::string_view document() {
    const std::size_t end = bytes_.find(kDocumentEnd);
    const std::string_view result = bytes_.substr(0, end);
    bytes_.remove_prefix(end == std::string_view::npos ? bytes_.size() : end + kDocumentEnd.size());
    return result;
  }

private:
  std::string_view bytes_;
};

/// The bits at the top of the last two bytes are 0 for the default of a limit.
SourceView::Options ReadLimits(ByteReader& reader) {
  SourceView::Options options;
  options.maximumSourceSize = 256 + reader.byte() * 16;
  options.parseOptions.maximumTreeNodes = 1 + reader.byte() % 128;

  const std::size_t depthAndPayload = reader.byte();
  options.parseOptions.maximumTreeDepth = 1 + depthAndPayload % 32;
  if (const std::size_t payload = depthAndPayload / 32; payload != 0) {
    options.parseOptions.maximumParsedPayloadSize = std::size_t{512} << payload;
  }

  const std::size_t entitiesAndCounts = reader.byte();
  options.maxEntitySubstitutions = entitiesAndCounts % 16;
  if (const std::size_t attributes = entitiesAndCounts / 16 % 4; attributes != 0) {
    options.maxAttributesPerElement = 2 * attributes;
    options.maxTotalAttributes = 4 * attributes;
  }
  if (const std::size_t textParts = entitiesAndCounts / 64; textParts != 0) {
    options.parseOptions.maximumContentProjectionChunks = textParts;
  }
  return options;
}

/// Text that the pane shows instead of a range of the document.
struct ModelDraft {
  std::size_t start = 0;
  std::size_t end = 0;
  std::string text;

  friend bool operator==(const ModelDraft& lhs, const ModelDraft& rhs) = default;
};

/// The text of a view, with the pane text computed here and not by the view.
struct ModelText {
  std::string source;
  std::vector<ModelDraft> drafts;

  /// Whether the drafts are in order, inside the source and have accepted text between them.
  [[nodiscard]] bool hasValidDrafts() const {
    std::optional<std::size_t> previousEnd;
    return std::ranges::all_of(drafts, [&](const ModelDraft& draft) {
      const bool valid = (!previousEnd || *previousEnd < draft.start) && draft.start <= draft.end &&
                         draft.end <= source.size();
      previousEnd = draft.end;
      return valid;
    });
  }

  /// @pre \ref hasValidDrafts
  [[nodiscard]] std::string pane() const {
    std::string result;
    std::size_t position = 0;
    for (const ModelDraft& draft : drafts) {
      result.append(source, position, draft.start - position);
      result.append(draft.text);
      position = draft.end;
    }
    result.append(source, position);
    return result;
  }

  /// Whether \p delta covers or touches a draft, as it does when that draft is accepted.
  [[nodiscard]] bool isNextToDraft(const SourceByteDelta& delta) const {
    return std::ranges::any_of(drafts, [&](const ModelDraft& draft) {
      return delta.start <= draft.end && draft.start <= delta.start + delta.oldLength;
    });
  }

  /// Apply \p delta to the source. Returns false if the source does not have its old text.
  bool applyToSource(const SourceByteDelta& delta) {
    if (delta.start > source.size() || delta.oldLength > source.size() - delta.start ||
        source.compare(delta.start, delta.oldLength, delta.oldText) != 0) {
      return false;
    }
    source.replace(delta.start, delta.oldLength, delta.newText);
    return true;
  }

  /// Apply \p delta to the source, and move the drafts with the text around them. Returns false if
  /// it would change the text of a draft.
  bool applyAroundDrafts(const SourceByteDelta& delta) {
    const std::size_t end = delta.start + delta.oldLength;
    const bool touchesDraft = std::ranges::any_of(drafts, [&](const ModelDraft& draft) {
      return draft.start == draft.end ? delta.start < draft.start && draft.start < end
                                      : delta.start < draft.end && draft.start < end;
    });
    if (touchesDraft || !applyToSource(delta)) {
      return false;
    }
    for (ModelDraft& draft : drafts) {
      // Text inserted exactly at a draft that replaces nothing goes behind it.
      const bool insertedBehind =
          delta.oldLength == 0 && draft.start == draft.end && draft.start == delta.start;
      if (draft.start >= end && !insertedBehind) {
        draft.start = draft.start - delta.oldLength + delta.newText.size();
        draft.end = draft.end - delta.oldLength + delta.newText.size();
      }
    }
    return true;
  }
};

ModelText ReadText(const SourceView& view) {
  ModelText result{.source = std::string(view.sourceText())};
  for (const SourceDraft& draft : view.drafts().entries()) {
    result.drafts.push_back({.start = draft.start, .end = draft.end, .text = draft.text});
  }
  return result;
}

/// Elements of \p document in document order.
std::vector<SVGElement> ListElements(SVGDocument& document) {
  std::vector<SVGElement> result;
  std::vector<SVGElement> pending{document.svgElement()};
  while (!pending.empty() && result.size() < kMaxListedElements) {
    const SVGElement element = pending.back();
    pending.pop_back();
    result.push_back(element);
    for (std::optional<SVGElement> child = element.lastChild(); child;
         child = child->previousSibling()) {
      pending.push_back(*child);
    }
  }
  return result;
}

/// Runs the steps of one input on a view, and stops the process at the first wrong result.
class Session {
public:
  Session(SourceView view, const SourceView::Options& options, ByteReader& reader)
      : view_(std::move(view)),
        options_(options),
        reader_(reader),
        state_(view_.document().handle().get()) {}

  void run() {
    checkText();
    for (step_ = 1; step_ <= kMaxSteps && !reader_.empty() && comparedBytes_ < kMaxComparedBytes;
         ++step_) {
      const ModelText before = ReadText(view_);
      runStep(reader_.byte() % kStepKinds, before);
      checkText();
    }
    retryDrafts(ReadText(view_));
    checkText();
  }

private:
  void runStep(std::size_t kind, const ModelText& before) {
    switch (kind) {
      case 0: typeText(before, /*deferDraftRetry=*/false); return;
      case 1: typeText(before, /*deferDraftRetry=*/true); return;
      case 2: typeWithoutVersion(before); return;
      case 3: typeAtInvalidPlace(before); return;
      case 4: retryDrafts(before); return;
      case 5: clearLimitDrafts(before); return;
      case 13: removeTextBetweenDrafts(before); return;
      default: runCanvasStep(kind, before); return;
    }
  }

  void runCanvasStep(std::size_t kind, const ModelText& before) {
    switch (kind) {
      case 6: setAttribute(before); return;
      case 7: removeAttribute(before); return;
      case 8: insertNewElement(before); return;
      case 9: removeElement(before); return;
      case 10: reinsertElement(before); return;
      case 11: moveElement(before); return;
      default: setText(before); return;
    }
  }

  [[noreturn]] void fail(std::string_view reason) const {
    std::cerr << "SourceView check failed at step " << step_ << ": " << reason << '\n';
    std::abort();
  }

  void require(bool condition, std::string_view reason) const {
    if (!condition) {
      fail(reason);
    }
  }

  // Steps from the source pane.

  SourceEdit readEdit(const std::string& pane) {
    const std::size_t start = reader_.offset() % (pane.size() + 1);
    const std::size_t length = std::min(reader_.byte(), pane.size() - start);
    return SourceEdit{.start = start, .end = start + length, .replacement = reader_.text()};
  }

  void applyEdit(const ModelText& before, const std::string& pane, const SourceEdit& edit,
                 bool canBeRefused) {
    const SourceEditResult result = view_.applyEdit(edit);
    const int outcomes = static_cast<int>(result.accepted) + static_cast<int>(result.keptAsDraft) +
                         static_cast<int>(result.refused);
    require(outcomes == 1, "an edit is not exactly one of accepted, draft and refused");
    require(canBeRefused || !result.refused, "an edit at a valid place is refused");
    std::string expected = pane;
    if (!result.refused) {
      expected.replace(edit.start, edit.end - edit.start, edit.replacement);
    }
    require(view_.paneText() == expected, "pane text after an edit in the pane");
    checkDeltas(before, view_.takePendingByteDeltas());
  }

  void typeText(const ModelText& before, bool deferDraftRetry) {
    const std::string pane = before.pane();
    SourceEdit edit = readEdit(pane);
    edit.expectedVersion = view_.sourceVersion();
    edit.deferDraftRetry = deferDraftRetry;
    applyEdit(before, pane, edit, /*canBeRefused=*/false);
    if (!deferDraftRetry) {
      requireNoDraftInValidPane();
    }
  }

  void typeWithoutVersion(const ModelText& before) {
    const std::string pane = before.pane();
    SourceEdit edit = readEdit(pane);
    edit.deferDraftRetry = true;
    applyEdit(before, pane, edit, /*canBeRefused=*/true);
  }

  /// Remove the accepted text between two drafts, so that they touch.
  void removeTextBetweenDrafts(const ModelText& before) {
    if (before.drafts.size() < 2) {
      return;
    }
    const std::size_t index = reader_.byte() % (before.drafts.size() - 1);
    std::size_t start = 0;
    std::size_t position = 0;
    for (std::size_t i = 0; i <= index; ++i) {
      start += before.drafts[i].start - position + before.drafts[i].text.size();
      position = before.drafts[i].end;
    }
    const std::size_t length = before.drafts[index + 1].start - position;
    applyEdit(before, before.pane(),
              SourceEdit{.start = start, .end = start + length, .deferDraftRetry = true},
              /*canBeRefused=*/false);
  }

  void typeAtInvalidPlace(const ModelText& before) {
    const std::string pane = before.pane();
    SourceEdit edit = readEdit(pane);
    switch (reader_.byte() % 3) {
      case 0: edit.expectedVersion = view_.sourceVersion() + 1; break;
      case 1: edit.end = pane.size() + 1; break;
      default:
        edit.start = pane.size() + 1;
        edit.end = pane.size();
        break;
    }
    require(view_.applyEdit(edit).refused, "an edit at an invalid place is not refused");
    requireUnchanged(before, "an edit at an invalid place changed the text");
  }

  /// Text that a new view can open must not stay a draft, and a draft must have a diagnostic.
  void requireNoDraftInValidPane() {
    require(view_.latestDiagnostic().has_value() == view_.hasDrafts(),
            "a diagnostic without a draft, or a draft without a diagnostic");
    if (!view_.hasDrafts()) {
      return;
    }
    const std::string pane = view_.paneText();
    comparedBytes_ += pane.size();
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    const ParseResult<SourceView> fresh = SourceView::Open(pane, warnings, options_);
    if (fresh.hasError()) {
      require(!IsLimit(fresh.error().kind) || view_.hasLimitError(),
              "no limit error for a pane that is over a limit");
    } else {
      require(fresh.result().sourceText() != pane, "drafts in a pane that can be opened");
    }
  }

  void retryDrafts(const ModelText& before) {
    const std::string pane = before.pane();
    const std::size_t accepted = view_.retryDrafts();
    require(view_.paneText() == pane, "pane text after a retry");
    if (accepted == 0) {
      require(view_.sourceText() == before.source, "a retry without a result changed the source");
    }
    checkDeltas(before, view_.takePendingByteDeltas());
    requireNoDraftInValidPane();
  }

  void clearLimitDrafts(const ModelText& before) {
    ModelText expected{.source = before.source};
    for (const SourceDraft& draft : view_.drafts().entries()) {
      if (!draft.limitExceeded) {
        expected.drafts.push_back({.start = draft.start, .end = draft.end, .text = draft.text});
      }
    }
    view_.clearLimitDrafts();
    const ModelText after = ReadText(view_);
    require(!view_.hasLimitError() && after.pane().size() <= view_.maximumSourceSize(),
            "text above a limit after the drafts above a limit are cleared");
    require(after.source == expected.source, "clearing drafts changed the source");
    if (expected.pane().size() <= view_.maximumSourceSize()) {
      require(after.drafts == expected.drafts, "a draft below the limits is cleared");
    } else {
      require(std::ranges::all_of(after.drafts,
                                  [&](const ModelDraft& draft) {
                                    return std::ranges::find(expected.drafts, draft) !=
                                           expected.drafts.end();
                                  }),
              "clearing drafts left another draft");
    }
  }

  // Steps through the DOM.

  SVGElement pickElement() {
    const std::vector<SVGElement> elements = ListElements(view_.document());
    return elements[reader_.byte() % elements.size()];
  }

  /// A place among the children of \p parent, or `std::nullopt` for the end.
  std::optional<SVGElement> pickReference(const SVGElement& parent) {
    std::optional<SVGElement> child = parent.firstChild();
    for (std::size_t index = reader_.byte() % 8; index > 0 && child; --index) {
      child = child->nextSibling();
    }
    return child;
  }

  void setAttribute(const ModelText& before) {
    SVGElement element = pickElement();
    const std::string name = reader_.name(kAttributeNames);
    const std::string value = reader_.text();
    checkDomEdit(before, element.setAttribute(std::string_view(name), value));
  }

  void removeAttribute(const ModelText& before) {
    SVGElement element = pickElement();
    const std::string name = reader_.name(kAttributeNames);
    element.removeAttribute(std::string_view(name));
    checkDomEdit(before, {});
  }

  void insertNewElement(const ModelText& before) {
    SVGElement parent = pickElement();
    const std::string tagName = reader_.name(kTagNames);
    Expected<SVGElement, DomError> element =
        SVGElement::CreateElement(view_.document(), std::string_view(tagName));
    if (!element.has_value()) {
      requireUnchanged(before, "a refused new element changed the text");
      return;
    }
    const std::string name = reader_.name(kAttributeNames);
    const std::string value = reader_.text();
    (void)element->setAttribute(std::string_view(name), value);
    const std::string content = reader_.text();
    (void)element->setTextContent(content);
    requireUnchanged(before, "an element outside the document changed the text");
    checkDomEdit(before, parent.insertBefore(*element, pickReference(parent)));
  }

  void removeElement(const ModelText& before) {
    const SVGElement element = pickElement();
    std::optional<SVGElement> parent = element.parentElement();
    if (!parent) {
      return;
    }
    const Expected<void, DomError> result = parent->removeChild(element);
    if (result.has_value() && detached_.size() < kMaxDetachedElements) {
      detached_.push_back(element);
    }
    checkDomEdit(before, result);
  }

  /// Insert an element that was removed before.
  void reinsertElement(const ModelText& before) {
    if (detached_.empty()) {
      return;
    }
    const std::size_t index = reader_.byte() % detached_.size();
    const SVGElement element = detached_[index];
    SVGElement parent = pickElement();
    const Expected<void, DomError> result = parent.insertBefore(element, pickReference(parent));
    if (result.has_value()) {
      detached_.erase(detached_.begin() + static_cast<std::ptrdiff_t>(index));
    }
    checkDomEdit(before, result);
  }

  void moveElement(const ModelText& before) {
    const SVGElement element = pickElement();
    SVGElement parent = pickElement();
    checkDomEdit(before, parent.insertBefore(element, pickReference(parent)));
  }

  void setText(const ModelText& before) {
    SVGElement element = pickElement();
    const std::string text = reader_.text();
    checkDomEdit(before, element.setTextContent(text));
  }

  // Undo and redo of a step belong here once a view keeps its own history. The step kinds are
  // numbered in runStep(), so a new one goes at the end to keep the meaning of the corpus files.

  // Checks.

  [[nodiscard]] std::optional<SourceView> open(std::string_view text) const {
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    ParseResult<SourceView> result = SourceView::Open(text, warnings, options_);
    if (result.hasError()) {
      return std::nullopt;
    }
    return std::move(result.result());
  }

  void requireUnchanged(const ModelText& before, std::string_view reason) {
    require(view_.sourceText() == before.source && view_.paneText() == before.pane() &&
                view_.takePendingByteDeltas().empty(),
            reason);
  }

  /// \p deltas must lead from the source text of \p before to the current one.
  void checkDeltas(ModelText before, const std::vector<SourceByteDelta>& deltas) const {
    for (const SourceByteDelta& delta : deltas) {
      require(before.applyToSource(delta), "a delta does not match the text it replaces");
    }
    require(view_.sourceText() == before.source, "the deltas do not give the source text");
  }

  /// An edit through the DOM changes the pane only where it changes the source. Drafts that are
  /// accepted afterwards change the source and not the pane.
  void checkDomEdit(const ModelText& before, const Expected<void, DomError>& result) {
    if (!result.has_value()) {
      requireUnchanged(before, "a refused edit changed the text");
      return;
    }
    const std::vector<SourceByteDelta> deltas = view_.takePendingByteDeltas();
    checkDeltas(before, deltas);
    const std::string pane = view_.paneText();
    if (deltas.empty() || before.isNextToDraft(deltas.front())) {
      // The edit itself may have changed nothing, and only led to a draft being accepted.
      if (pane == before.pane()) {
        return;
      }
    }
    ModelText expected = before;
    for (const SourceByteDelta& delta : deltas) {
      if (!expected.applyAroundDrafts(delta)) {
        break;
      }
      if (expected.pane() == pane) {
        return;
      }
    }
    fail("pane text after an edit through the DOM");
  }

  void checkText() {
    const ModelText text = ReadText(view_);
    require(view_.document().handle().get() == state_, "the document was replaced");
    require(text.hasValidDrafts(), "drafts overlap, are out of order or are outside the source");
    require(view_.paneText() == text.pane(), "pane text differs from the source with its drafts");
    checkLengths(text.source.size());
    checkSizeLimit(text);

    comparedBytes_ += text.source.size();
    std::optional<SourceView> fresh = open(text.source);
    if (!fresh) {
      fail("the source text cannot be opened");
    }
    require(fresh->sourceText() == text.source, "a new view has another source text");
    svg::tests::DocumentParityOptions options;
    options.checkRevision = false;
    options.checkPreparedRenderState = false;
    const svg::tests::ParityReport report =
        svg::tests::CompareDocumentsParity(view_.document(), fresh->document(), 0, options);
    if (!report.ok()) {
      std::cerr << report << '\n';
      fail("the document differs from a new one with the same source text");
    }
  }

  /// The accepted text always fits. The size of the pane is an error of the view, and no draft has
  /// it.
  void checkSizeLimit(const ModelText& text) const {
    require(text.source.size() <= view_.maximumSourceSize(), "the accepted text is too large");
    const bool isPaneTooLarge = text.pane().size() > view_.maximumSourceSize();
    const std::optional<ParseDiagnostic> latest = view_.latestDiagnostic();
    require((latest && latest->kind == DiagnosticKind::SourceSizeLimit) == isPaneTooLarge,
            "the size error does not fit the size of the pane");
    require(!isPaneTooLarge || view_.hasLimitError(),
            "a pane that is too large has no limit error");
    for (const SourceDraft& draft : view_.drafts().entries()) {
      require(draft.diagnostic.kind != DiagnosticKind::SourceSizeLimit,
              "a draft has the size error of the pane");
    }
  }

  void checkLengths(std::size_t sourceSize) const {
    require(view_.verifyLengthSumsForTesting(), "the lengths of the nodes do not add up");
    const std::optional<SourceRange> root = view_.nodeRange(view_.document().svgElement());
    require(root && root->start.offset == view_.prologBytes() && root->end.offset &&
                *root->end.offset + view_.epilogBytes() == sourceSize,
            "the lengths do not add up to the source text");
  }

  SourceView view_;
  SourceView::Options options_;
  ByteReader& reader_;
  const DocumentState* state_;  ///< The document at the start, which no step may replace.
  std::vector<SVGElement> detached_;
  std::size_t step_ = 0;
  std::size_t comparedBytes_ = 0;
};

}  // namespace

extern "C" int LLVMFuzzerInitialize(int* /*argc*/, char*** argv) {
  donner::tests::InitializeFuzzerPackagedResourceFixtures((*argv)[0]);
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (size > kMaxInputBytes) {
    return 0;
  }
  ByteReader reader(std::string_view(reinterpret_cast<const char*>(data), size));
  const SourceView::Options options = ReadLimits(reader);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(reader.document(), warnings, options);
  if (opened.hasError()) {
    return 0;
  }
  Session(std::move(opened.result()), options, reader).run();
  return 0;
}

}  // namespace donner::svg::source
