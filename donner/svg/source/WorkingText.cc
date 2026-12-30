#include "donner/svg/source/WorkingText.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "donner/base/Utils.h"

namespace donner::svg::source {

WorkingText::WorkingText(std::string_view original) : size_(original.size()) {
  pieces_.reserve(original.size() / kPieceBytes + 1);
  for (std::size_t start = 0; start < original.size(); start += kPieceBytes) {
    pieces_.push_back(Piece{.original = original.substr(start, kPieceBytes)});
  }
}

void WorkingText::replace(std::size_t start, std::size_t length, std::string_view newText) {
  UTILS_RELEASE_ASSERT_MSG(start <= size_ && length <= size_ - start,
                           "Change of the working text out of bounds");
  if (pieces_.empty()) {
    pieces_.emplace_back();
  }
  const Place first = find(start);
  const Place last = find(start + length);
  std::string merged(pieces_[first.piece].text().substr(0, first.offset));
  merged.append(newText);
  merged.append(pieces_[last.piece].text().substr(last.offset));
  bytesCopied_ += merged.size();

  pieces_[first.piece] = Piece{.changed = std::move(merged), .isChanged = true};
  pieces_.erase(pieces_.begin() + static_cast<std::ptrdiff_t>(first.piece) + 1,
                pieces_.begin() + static_cast<std::ptrdiff_t>(last.piece) + 1);
  size_ = size_ - length + newText.size();
  splitLargePiece(first.piece);
}

std::string WorkingText::slice(std::size_t start, std::size_t length) const {
  UTILS_RELEASE_ASSERT_MSG(start <= size_ && length <= size_ - start,
                           "Working source slice out of bounds");
  std::string result;
  result.reserve(length);
  Place place = find(start);
  while (result.size() < length) {
    result.append(pieces_[place.piece].text().substr(place.offset, length - result.size()));
    place = Place{.piece = place.piece + 1};
  }
  return result;
}

WorkingText::Place WorkingText::find(std::size_t offset) const {
  Place place{.offset = offset};
  while (place.piece + 1 < pieces_.size() && place.offset >= pieces_[place.piece].text().size()) {
    place.offset -= pieces_[place.piece].text().size();
    ++place.piece;
  }
  return place;
}

void WorkingText::splitLargePiece(std::size_t index) {
  if (pieces_[index].text().size() <= 2 * kPieceBytes) {
    return;
  }
  const std::string text = std::move(pieces_[index].changed);
  std::vector<Piece> parts;
  for (std::size_t start = 0; start < text.size(); start += kPieceBytes) {
    parts.push_back(Piece{.changed = text.substr(start, kPieceBytes), .isChanged = true});
  }
  bytesCopied_ += text.size();
  pieces_[index] = std::move(parts.front());
  pieces_.insert(pieces_.begin() + static_cast<std::ptrdiff_t>(index) + 1,
                 std::make_move_iterator(parts.begin() + 1), std::make_move_iterator(parts.end()));
}

}  // namespace donner::svg::source
