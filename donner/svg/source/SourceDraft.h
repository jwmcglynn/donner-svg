#pragma once
/// @file

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/Utils.h"

namespace donner::svg::source {

/// What is known about the text of a draft. The first values know less than the later ones.
enum class SourceDraftState : std::uint8_t {
  WaitsForRoom,    ///< The accepted text or that of the pane has no room for the draft.
  NeedsWholeText,  ///< Only a read of the whole text can accept the draft.
  HasError,        ///< The draft has an error of its own.
};

/**
 * One unaccepted source-pane edit stored against the accepted document byte coordinates.
 *
 * The document text always matches the live tree; the source pane displays each draft's
 * \ref text in place of the accepted bytes `[start, end)`.
 */
struct SourceDraft {
  /// Inclusive start offset in accepted document bytes.
  std::size_t start = 0;
  /// Exclusive end offset in accepted document bytes.
  std::size_t end = 0;
  /// Text displayed in the source pane instead of `[start, end)`.
  std::string text;
  /// Diagnostic describing why the draft has not been accepted into the tree. Its range is in the
  /// text of the source pane.
  ParseDiagnostic diagnostic;
  /// True when the draft exceeded a resource limit, alone or together with the other drafts (blocks
  /// saving until resolved). The size of the text is none of them, because it belongs to the whole
  /// pane.
  bool limitExceeded = false;
  /// If this is not \ref SourceDraftState::HasError, \ref diagnostic can be about other text.
  SourceDraftState state = SourceDraftState::HasError;

  /// Whether this draft covers or sits inside `[rangeStart, rangeEnd)`.
  [[nodiscard]] bool overlapsRange(std::size_t rangeStart, std::size_t rangeEnd) const {
    if (start == end) {
      return (rangeStart == rangeEnd) ? (start == rangeStart)
                                      : (start > rangeStart && start < rangeEnd);
    }
    return start < rangeEnd && rangeStart < end;
  }
};

/**
 * Sorted, non-overlapping collection of \ref SourceDraft entries.
 *
 * Touching drafts are merged into one entry, and a cap limits memory growth by merging adjacent
 * drafts when the list exceeds \ref kMaxDrafts.
 */
class SourceDraftList {
public:
  /// Maximum number of separate draft entries kept before adjacent entries coalesce.
  static constexpr std::size_t kMaxDrafts = 64;

  /// Current drafts sorted by accepted document byte offset.
  [[nodiscard]] const std::vector<SourceDraft>& entries() const UTILS_LIFETIME_BOUND {
    return drafts_;
  }

  /// Mutable view for in-place retry passes.
  [[nodiscard]] std::vector<SourceDraft>& mutableEntries() UTILS_LIFETIME_BOUND { return drafts_; }

  /// Whether no drafts are pending.
  [[nodiscard]] bool empty() const { return drafts_.empty(); }

  /// Whether any draft is flagged as exceeding a resource limit.
  [[nodiscard]] bool hasLimitError() const {
    return std::ranges::any_of(drafts_, [](const SourceDraft& d) { return d.limitExceeded; });
  }

  /// Whether any non-limit (syntax) draft is pending.
  [[nodiscard]] bool hasSyntaxDrafts() const {
    return std::ranges::any_of(drafts_, [](const SourceDraft& d) { return !d.limitExceeded; });
  }

  /// Clear all drafts.
  void clear() { drafts_.clear(); }

  /// Return true if any draft overlaps `[start, end)`.
  [[nodiscard]] bool overlaps(std::size_t start, std::size_t end) const {
    return std::ranges::any_of(
        drafts_, [start, end](const SourceDraft& d) { return d.overlapsRange(start, end); });
  }

  /// Drop all limit-exceeded drafts.
  void eraseLimitDrafts() {
    std::erase_if(drafts_, [](const SourceDraft& d) { return d.limitExceeded; });
  }

  /// Insert or merge \p draft, dropping it if its text equals the accepted document bytes.
  void insertOrMerge(std::string_view documentText, SourceDraft draft);

  /// Shift draft offsets after an accepted document edit replacing `[offset, offset + oldLen)`
  /// with \p newLen bytes, and join the drafts that touch then. Caller must ensure the edit does
  /// not overlap any draft interior.
  /// When \p insertBeforePointDraft is true, a point insertion at a point draft's offset shifts
  /// that draft forward instead of leaving it at \p offset.
  void shiftAfterDocumentEdit(std::size_t offset, std::size_t oldLen, std::size_t newLen,
                              bool insertBeforePointDraft = false);

  /// Make one draft of drafts that have no accepted text between them. This is needed after every
  /// change of the positions, because the range of a draft identifies it.
  void joinTouching();

  /// Move the diagnostics with their text after \p newLen bytes replaced `[paneStart, paneStart +
  /// oldLen)` in the source pane.
  void shiftDiagnosticsAfterPaneEdit(std::size_t paneStart, std::size_t oldLen, std::size_t newLen);

  /// Build the full source-pane text by substituting every draft into \p documentText.
  [[nodiscard]] std::string buildPaneText(std::string_view documentText) const;

  /// Map a pane-space byte offset to the corresponding document-space offset.
  [[nodiscard]] std::size_t paneToDocumentOffset(std::size_t paneOffset) const;

  /// Map a document-space byte offset outside drafts to the corresponding pane-space offset.
  [[nodiscard]] std::size_t documentToPaneOffset(std::size_t docOffset) const;

  /// The size of the source-pane text if the accepted text has \p documentSize bytes.
  [[nodiscard]] std::size_t paneSize(std::size_t documentSize) const {
    return documentToPaneOffset(documentSize);
  }

  /// Resolved document-space span for one pane-space text edit.
  struct ResolvedPaneEdit {
    /// Inclusive start offset in accepted document bytes.
    std::size_t docStart = 0;
    /// Exclusive end offset in accepted document bytes.
    std::size_t docEnd = 0;
    /// Replacement text covering `[docStart, docEnd)` with any overlapped drafts merged in.
    std::string replacement;
    /// Document `[start, end)` spans of drafts whose text was folded into \ref replacement.
    std::vector<std::pair<std::size_t, std::size_t>> foldedDraftRanges;
    /// True when the pane edit ended at or before a point draft's pane start.
    bool insertBeforePointDraft = false;
  };

  /// Resolve a pane-space edit `[paneStart, paneEnd) -> replacement` into accepted document
  /// coordinates, expanding across and merging any overlapped drafts accurately.
  [[nodiscard]] ResolvedPaneEdit resolvePaneEdit(std::string_view documentText,
                                                 std::size_t paneStart, std::size_t paneEnd,
                                                 std::string_view replacement) const;

  /// Erase every draft strictly contained within `[rangeStart, rangeEnd)`.
  void eraseWithin(std::size_t rangeStart, std::size_t rangeEnd);

  /// Drop any draft matching exact document range `[start, end)`.
  void eraseDraftExact(std::size_t start, std::size_t end);

private:
  void coalesceAdjacentIfOverCap(std::string_view documentText);

  std::vector<SourceDraft> drafts_;
};

}  // namespace donner::svg::source
