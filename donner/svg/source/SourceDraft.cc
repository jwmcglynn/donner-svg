#include "donner/svg/source/SourceDraft.h"

#include <algorithm>
#include <string>

#include "donner/base/FileOffset.h"

namespace donner::svg::source {
namespace {

bool CanMergeDrafts(const SourceDraft& left, const SourceDraft& right) {
  return left.end >= right.start;
}

SourceDraft MergeTwoDrafts(std::string_view documentText, const SourceDraft& left,
                           const SourceDraft& right) {
  SourceDraft merged;
  merged.start = std::min(left.start, right.start);
  merged.end = std::max(left.end, right.end);
  merged.text = left.text;
  if (right.start > left.end && right.start <= documentText.size()) {
    merged.text.append(documentText.substr(left.end, right.start - left.end));
  }
  merged.text.append(right.text);
  const SourceDraft& reported = left.limitExceeded && !right.limitExceeded ? left : right;
  merged.diagnostic = reported.diagnostic;
  merged.limitExceeded = reported.limitExceeded;
  merged.needsWholeText = reported.needsWholeText;
  return merged;
}

std::string_view SafeSlice(std::string_view text, std::size_t start, std::size_t end) {
  if (start >= text.size() || end <= start) {
    return {};
  }
  return text.substr(start, std::min(end, text.size()) - start);
}

SourceDraft MergeOverlapping(std::string_view documentText, SourceDraft acc, SourceDraft draft) {
  // INVARIANT: Folded drafts are erased before `insertOrMerge` is called, so any remaining draft
  // that touches `draft` sits strictly before or after it (including two point drafts at the same
  // offset, where `draft` was typed in front of `acc`).
  if (draft.end <= acc.start) {
    return MergeTwoDrafts(documentText, draft, acc);
  }
  if (draft.start >= acc.end) {
    return MergeTwoDrafts(documentText, acc, draft);
  }
  if (draft.start <= acc.start && draft.end >= acc.end) {
    draft.limitExceeded = acc.limitExceeded || draft.limitExceeded;
    return draft;
  }
  acc.start = std::min(draft.start, acc.start);
  acc.end = std::max(draft.end, acc.end);
  acc.text = std::move(draft.text);
  acc.diagnostic = std::move(draft.diagnostic);
  acc.limitExceeded = acc.limitExceeded || draft.limitExceeded;
  acc.needsWholeText = draft.needsWholeText;
  return acc;
}

}  // namespace

void SourceDraftList::insertOrMerge(std::string_view documentText, SourceDraft draft) {
  if (draft.text == SafeSlice(documentText, draft.start, draft.end)) {
    eraseWithin(draft.start, draft.end);
    return;
  }
  auto it = std::ranges::lower_bound(drafts_, draft.start, {},
                                     [](const SourceDraft& entry) { return entry.end; });
  if (it != drafts_.end() && CanMergeDrafts(draft, *it)) {
    const std::size_t incomingStart = draft.start;
    const std::size_t incomingEnd = draft.end;
    *it = MergeOverlapping(documentText, std::move(*it), std::move(draft));
    auto next = std::next(it);
    while (next != drafts_.end() && CanMergeDrafts(*it, *next)) {
      if (incomingStart <= next->start && incomingEnd >= next->end) {
        it->limitExceeded = it->limitExceeded || next->limitExceeded;
      } else {
        *it = MergeTwoDrafts(documentText, *it, *next);
      }
      next = drafts_.erase(next);
    }
    if (it->text == SafeSlice(documentText, it->start, it->end)) {
      drafts_.erase(it);
    }
  } else {
    auto insertPos = std::ranges::lower_bound(drafts_, draft.start, {},
                                              [](const SourceDraft& entry) { return entry.start; });
    drafts_.insert(insertPos, std::move(draft));
  }
  coalesceAdjacentIfOverCap(documentText);
}

void SourceDraftList::shiftAfterDocumentEdit(std::size_t offset, std::size_t oldLen,
                                             std::size_t newLen, bool insertBeforePointDraft) {
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(newLen) - static_cast<std::ptrdiff_t>(oldLen);
  const std::size_t editEnd = offset + oldLen;
  for (SourceDraft& draft : drafts_) {
    const bool insertedBehind =
        oldLen == 0 && !insertBeforePointDraft && draft.start == draft.end && draft.start == offset;
    if (draft.start >= editEnd && !insertedBehind) {
      draft.start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.start) + delta);
      draft.end = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(draft.end) + delta);
    }
  }
  joinTouching();
}

void SourceDraftList::joinTouching() {
  std::vector<SourceDraft> joined;
  joined.reserve(drafts_.size());
  for (SourceDraft& draft : drafts_) {
    if (!joined.empty() && CanMergeDrafts(joined.back(), draft)) {
      joined.back() = MergeTwoDrafts(/*documentText=*/{}, joined.back(), draft);
    } else {
      joined.push_back(std::move(draft));
    }
  }
  drafts_ = std::move(joined);
}

void SourceDraftList::shiftDiagnosticsAfterPaneEdit(std::size_t paneStart, std::size_t oldLen,
                                                    std::size_t newLen) {
  const auto shift = [=](FileOffset& position) {
    if (!position.offset.has_value() || *position.offset <= paneStart) {
      return;
    }
    const std::size_t offset = *position.offset;
    position = FileOffset::Offset(offset >= paneStart + oldLen
                                      ? offset - oldLen + newLen
                                      : paneStart + std::min(offset - paneStart, newLen));
  };
  for (SourceDraft& draft : drafts_) {
    shift(draft.diagnostic.range.start);
    shift(draft.diagnostic.range.end);
  }
}

std::string SourceDraftList::buildPaneText(std::string_view documentText) const {
  if (drafts_.empty()) {
    return std::string(documentText);
  }
  std::string out;
  out.reserve(documentText.size());
  std::size_t cursor = 0;
  for (const SourceDraft& draft : drafts_) {
    if (draft.start > cursor) {
      out.append(SafeSlice(documentText, cursor, draft.start));
    }
    out.append(draft.text);
    cursor = std::max(cursor, draft.end);
  }
  if (cursor < documentText.size()) {
    out.append(documentText.substr(cursor));
  }
  return out;
}

std::size_t SourceDraftList::paneToDocumentOffset(std::size_t paneOffset) const {
  std::size_t paneCursor = 0;
  std::size_t docCursor = 0;
  for (const SourceDraft& draft : drafts_) {
    const std::size_t cleanLen = draft.start > docCursor ? draft.start - docCursor : 0;
    if (paneOffset <= paneCursor + cleanLen) {
      return docCursor + (paneOffset - paneCursor);
    }
    paneCursor += cleanLen;
    docCursor = draft.end;
    if (paneOffset < paneCursor + draft.text.size()) {
      return draft.start;
    }
    paneCursor += draft.text.size();
  }
  return docCursor + (paneOffset - paneCursor);
}

std::size_t SourceDraftList::documentToPaneOffset(std::size_t docOffset) const {
  std::ptrdiff_t shift = 0;
  for (const SourceDraft& draft : drafts_) {
    if (draft.end <= docOffset) {
      shift += static_cast<std::ptrdiff_t>(draft.text.size()) -
               static_cast<std::ptrdiff_t>(draft.end - draft.start);
    }
  }
  return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(docOffset) + shift);
}

namespace {

struct PaneSpanMap {
  std::size_t paneStart = 0;
  std::size_t paneEnd = 0;
  std::size_t firstDoc = 0;
  std::size_t lastDoc = 0;
  std::size_t firstPane = 0;
  std::size_t lastPane = 0;
  bool foundStart = false;
  bool foundEnd = false;

  void mapClean(std::size_t cleanPaneStart, std::size_t cleanDocStart, std::size_t cleanLen) {
    if (!foundStart && paneStart <= cleanPaneStart + cleanLen) {
      firstPane = paneStart;
      firstDoc = cleanDocStart + (paneStart - cleanPaneStart);
      foundStart = true;
    }
    if (!foundEnd && paneEnd <= cleanPaneStart + cleanLen) {
      lastPane = paneEnd;
      lastDoc = cleanDocStart + (paneEnd - cleanPaneStart);
      foundEnd = true;
    }
  }

  void mapDraft(std::size_t dPaneStart, std::size_t dPaneEnd, const SourceDraft& draft) {
    if (!foundStart && paneStart <= dPaneEnd) {
      firstPane = dPaneStart;
      firstDoc = draft.start;
      foundStart = true;
    }
    if (!foundEnd && paneEnd <= dPaneEnd) {
      lastPane = (paneEnd == dPaneStart) ? dPaneStart : dPaneEnd;
      lastDoc = (paneEnd == dPaneStart) ? draft.start : draft.end;
      foundEnd = true;
    }
  }
};

std::vector<std::pair<std::size_t, std::size_t>> CollectFoldedDrafts(
    const std::vector<SourceDraft>& drafts, std::size_t firstPane, std::size_t lastPane,
    std::size_t firstDoc, std::size_t lastDoc) {
  std::vector<std::pair<std::size_t, std::size_t>> folded;
  std::size_t scanPane = 0;
  std::size_t scanDoc = 0;
  for (const SourceDraft& draft : drafts) {
    const std::size_t cleanLen = draft.start > scanDoc ? draft.start - scanDoc : 0;
    scanPane += cleanLen;
    const std::size_t dPaneEnd = scanPane + draft.text.size();
    if (scanPane >= firstPane && dPaneEnd <= lastPane && draft.start >= firstDoc &&
        draft.end <= lastDoc) {
      folded.emplace_back(draft.start, draft.end);
    }
    scanPane = dPaneEnd;
    scanDoc = draft.end;
  }
  return folded;
}

std::string BuildMergedPaneReplacement(const std::vector<SourceDraft>& drafts,
                                       std::string_view documentText, std::size_t firstPane,
                                       std::size_t lastPane, std::size_t paneStart,
                                       std::size_t paneEnd, std::string_view replacement) {
  std::string merged;
  merged.reserve((lastPane - firstPane) + replacement.size());
  std::size_t slicePane = 0;
  std::size_t sliceDoc = 0;
  auto appendSlice = [&](std::size_t segPaneStart, std::string_view bytes) {
    const std::size_t lo = std::max(segPaneStart, firstPane);
    const std::size_t hi = std::min(segPaneStart + bytes.size(), lastPane);
    if (hi > lo) {
      merged.append(bytes.substr(lo - segPaneStart, hi - lo));
    }
  };
  for (const SourceDraft& draft : drafts) {
    const std::size_t cleanLen = draft.start > sliceDoc ? draft.start - sliceDoc : 0;
    if (cleanLen > 0) {
      appendSlice(slicePane, SafeSlice(documentText, sliceDoc, draft.start));
    }
    slicePane += cleanLen;
    appendSlice(slicePane, draft.text);
    slicePane += draft.text.size();
    sliceDoc = draft.end;
    if (slicePane >= lastPane) {
      break;
    }
  }
  if (slicePane < lastPane && sliceDoc < documentText.size()) {
    appendSlice(slicePane, documentText.substr(sliceDoc));
  }
  const std::size_t relStart = std::min(paneStart - firstPane, merged.size());
  const std::size_t relEnd = std::min(paneEnd - firstPane, merged.size());
  merged.replace(relStart, relEnd - relStart, replacement);
  return merged;
}

}  // namespace

SourceDraftList::ResolvedPaneEdit SourceDraftList::resolvePaneEdit(
    std::string_view documentText, std::size_t paneStart, std::size_t paneEnd,
    std::string_view replacement) const {
  if (drafts_.empty()) {
    return ResolvedPaneEdit{
        .docStart = paneStart,
        .docEnd = paneEnd,
        .replacement = std::string(replacement),
    };
  }
  PaneSpanMap map{.paneStart = paneStart, .paneEnd = paneEnd};
  bool insertBeforePointDraft = false;
  std::size_t paneCursor = 0;
  std::size_t docCursor = 0;
  for (const SourceDraft& draft : drafts_) {
    const std::size_t cleanLen = draft.start > docCursor ? draft.start - docCursor : 0;
    map.mapClean(paneCursor, docCursor, cleanLen);
    paneCursor += cleanLen;
    if (draft.start == draft.end && paneEnd == paneCursor) {
      insertBeforePointDraft = true;
    }
    map.mapDraft(paneCursor, paneCursor + draft.text.size(), draft);
    paneCursor += draft.text.size();
    docCursor = draft.end;
  }
  const std::size_t tailLen = documentText.size() > docCursor ? documentText.size() - docCursor : 0;
  map.mapClean(paneCursor, docCursor, tailLen);
  const std::size_t totalPaneSize = paneCursor + tailLen;
  const std::size_t firstPane = map.foundStart ? std::min(map.firstPane, totalPaneSize) : paneStart;
  const std::size_t lastPane =
      map.foundEnd ? std::min(std::max(map.lastPane, firstPane), totalPaneSize) : paneEnd;
  const std::size_t firstDoc = map.foundStart ? map.firstDoc : documentText.size();
  const std::size_t lastDoc = map.foundEnd ? map.lastDoc : documentText.size();
  return ResolvedPaneEdit{
      .docStart = firstDoc,
      .docEnd = lastDoc,
      .replacement = BuildMergedPaneReplacement(drafts_, documentText, firstPane, lastPane,
                                                paneStart, paneEnd, replacement),
      .foldedDraftRanges = CollectFoldedDrafts(drafts_, firstPane, lastPane, firstDoc, lastDoc),
      .insertBeforePointDraft = insertBeforePointDraft,
  };
}

void SourceDraftList::eraseWithin(std::size_t rangeStart, std::size_t rangeEnd) {
  std::erase_if(drafts_, [rangeStart, rangeEnd](const SourceDraft& draft) {
    if (draft.start == draft.end) {
      return rangeStart == rangeEnd ? (draft.start == rangeStart)
                                    : (draft.start > rangeStart && draft.start < rangeEnd);
    }
    return draft.start >= rangeStart && draft.end <= rangeEnd;
  });
}

void SourceDraftList::eraseDraftExact(std::size_t start, std::size_t end) {
  std::erase_if(drafts_, [start, end](const SourceDraft& draft) {
    return draft.start == start && draft.end == end;
  });
}

void SourceDraftList::coalesceAdjacentIfOverCap(std::string_view documentText) {
  while (drafts_.size() > kMaxDrafts) {
    std::size_t bestIndex = 0;
    std::size_t bestGap = drafts_[1].start - drafts_[0].end;
    for (std::size_t i = 1; i + 1 < drafts_.size(); ++i) {
      const std::size_t gap = drafts_[i + 1].start - drafts_[i].end;
      if (gap < bestGap) {
        bestGap = gap;
        bestIndex = i;
      }
    }
    drafts_[bestIndex] = MergeTwoDrafts(documentText, drafts_[bestIndex], drafts_[bestIndex + 1]);
    drafts_.erase(drafts_.begin() + static_cast<std::ptrdiff_t>(bestIndex + 1));
  }
}

}  // namespace donner::svg::source
