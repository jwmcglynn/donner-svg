#pragma once
/// @file

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseDiagnostic.h"

namespace donner::svg::source {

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
  /// Diagnostic describing why the draft has not been accepted into the tree.
  ParseDiagnostic diagnostic;
  /// True when the draft exceeded a resource limit (blocks saving until resolved).
  bool limitExceeded = false;

  /// Whether this draft covers or sits inside `[rangeStart, rangeEnd)`.
  [[nodiscard]] bool overlapsRange(std::size_t rangeStart, std::size_t rangeEnd) const {
    if (start == end) {
      // Point insertion draft sits strictly inside (rangeStart, rangeEnd), or equals a point edit.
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
  [[nodiscard]] const std::vector<SourceDraft>& entries() const { return drafts_; }

  /// Mutable view for in-place retry passes.
  [[nodiscard]] std::vector<SourceDraft>& mutableEntries() { return drafts_; }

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

  /// Return true if a DOM edit replacing `[start, end)` overlaps the interior of any draft.
  /// Point edits at either edge of a point draft do not overlap it (insertions go behind it).
  [[nodiscard]] bool overlapsDomEdit(std::size_t start, std::size_t end) const {
    return std::ranges::any_of(drafts_, [start, end](const SourceDraft& d) {
      if (d.start == d.end) {
        return start < d.start && d.start < end;
      }
      return start < d.end && d.start < end;
    });
  }

  /// Return true if any non-limit (syntax) draft overlaps `[start, end)`.
  [[nodiscard]] bool overlapsSyntaxDraft(std::size_t start, std::size_t end) const {
    return std::ranges::any_of(drafts_, [start, end](const SourceDraft& d) {
      return !d.limitExceeded && d.overlapsRange(start, end);
    });
  }

  /// Drop any limit-exceeded draft overlapping `[start, end)`.
  void eraseOverlappingLimitDrafts(std::size_t start, std::size_t end) {
    std::erase_if(drafts_, [start, end](const SourceDraft& d) {
      return d.limitExceeded && d.overlapsRange(start, end);
    });
  }

  /// Drop all limit-exceeded drafts.
  void eraseLimitDrafts() {
    std::erase_if(drafts_, [](const SourceDraft& d) { return d.limitExceeded; });
  }

  /// Insert or merge \p draft, dropping it if its text equals the accepted document bytes.
  void insertOrMerge(std::string_view documentText, SourceDraft draft);

  /// Shift draft offsets after an accepted document edit replacing `[offset, offset + oldLen)`
  /// with \p newLen bytes. Caller must ensure the edit does not overlap any draft interior.
  void shiftAfterDocumentEdit(std::size_t offset, std::size_t oldLen, std::size_t newLen);

  /// Build the full source-pane text by substituting every draft into \p documentText.
  [[nodiscard]] std::string buildPaneText(std::string_view documentText) const;

  /// Map a pane-space byte offset to the corresponding document-space offset.
  [[nodiscard]] std::size_t paneToDocumentOffset(std::size_t paneOffset) const;

  /// Map a document-space byte offset outside drafts to the corresponding pane-space offset.
  [[nodiscard]] std::size_t documentToPaneOffset(std::size_t docOffset) const;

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

  /// Return the draft covering accepted offset \p docOffset (or immediately touching it), if any.
  [[nodiscard]] std::optional<std::size_t> findCovering(std::size_t docStart,
                                                        std::size_t docEnd) const;

private:
  void coalesceAdjacentIfOverCap(std::string_view documentText);

  std::vector<SourceDraft> drafts_;
};

}  // namespace donner::svg::source
