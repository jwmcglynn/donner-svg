#include "donner/svg/text/VisualTextLength.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace donner::svg {

VisualTextLength::VisualTextLength(std::span<const VisualLengthCell> cells, size_t& work)
    : work_(work) {
  cells_.reserve(cells.size());
  double end = cells.empty() ? 0.0 : cells.front().start;
  for (const VisualLengthCell& cell : cells) {
    cells_.push_back({.value = cell, .gap = cell.start - end});
    end = cell.start + cell.length;
  }
}

bool VisualTextLength::spend(size_t visits) {
  if (visits > work_) {
    work_ = 0;
    return false;
  }
  work_ -= visits;
  return true;
}

bool VisualTextLength::sameBlock(size_t first, size_t second) const {
  return cells_[first].block != kNoBlock && cells_[first].block == cells_[second].block;
}

std::optional<double> VisualTextLength::startOf(size_t index) {
  double distance = 0;
  size_t current = index;
  for (; current > 0 && !cells_[current].value.absolute; --current) {
    distance += cells_[current].gap + cells_[current - 1].value.length;
  }
  if (!spend(index - current + 1)) {
    return std::nullopt;
  }
  return cells_[current].value.start + distance;
}

VisualTextLength::Linear VisualTextLength::gapBefore(size_t index, bool inside) const {
  const Cell& cell = cells_[index];
  return inside && !sameBlock(index - 1, index) ? Linear{cell.fixedGap, cell.gap - cell.fixedGap}
                                                : Linear{cell.gap, 0};
}

VisualTextLength::Linear VisualTextLength::lengthOf(size_t index, bool inside) const {
  const Cell& cell = cells_[index];
  return inside && cell.block == kNoBlock ? Linear{0, cell.value.length}
                                          : Linear{cell.value.length, 0};
}

template <typename Fn>
bool VisualTextLength::visit(std::span<const size_t> members, const Fn& fn) {
  const size_t first = members.front();
  const size_t last = members.back();
  if (!spend(last - first + 1)) {
    return false;
  }
  std::optional<double> origin;
  Linear end;
  auto member = members.begin();
  bool previousOwned = false;
  for (size_t index = first; index <= last; ++index) {
    const Cell& cell = cells_[index];
    const bool owned = *member == index;
    Linear start;
    if (index != first && cell.value.absolute) {
      if (!origin && !(origin = startOf(first))) {
        return false;
      }
      start.constant = cell.value.start - *origin;
    } else if (index != first) {
      start = end + gapBefore(index, previousOwned && owned);
    }
    end = start + lengthOf(index, owned);
    if (owned) {
      fn(start, end);
      ++member;
    }
    previousOwned = owned;
  }
  return true;
}

std::optional<std::pair<VisualTextLength::Linear, VisualTextLength::Linear>>
VisualTextLength::bounds(std::span<const size_t> members, double scale) {
  // INVARIANT: Between edges that meet at `scale`, the one further out at a larger scale wins.
  const auto less = [scale](const Linear& a, const Linear& b) {
    if (std::isinf(scale)) {
      return std::pair(a.slope, a.constant) < std::pair(b.slope, b.constant);
    }
    return std::pair(a.at(scale), a.slope) < std::pair(b.at(scale), b.slope);
  };
  std::optional<std::pair<Linear, Linear>> result;
  const bool complete = visit(members, [&](const Linear& start, const Linear& end) {
    if (!result) {
      result = std::pair(start, end);
      return;
    }
    result->first = std::min(result->first, start, less);
    result->second = std::max(result->second, end, less);
  });
  return complete ? result : std::nullopt;
}

std::optional<double> VisualTextLength::extent(std::span<const size_t> members) {
  const auto edges = bounds(members, 1.0);
  return edges ? std::optional(edges->second.at(1.0) - edges->first.at(1.0)) : std::nullopt;
}

std::optional<double> VisualTextLength::scaleFor(std::span<const size_t> members, double target) {
  // INVARIANT: The length is a convex, piecewise linear function of the scale, so following its
  // tangents from an infinite scale reaches the largest scale that gives the target. A single step
  // is enough unless the outermost cells change with the scale.
  constexpr int kMaximumSteps = 32;
  double scale = std::numeric_limits<double>::infinity();
  for (int step = 0; step < kMaximumSteps; ++step) {
    const auto edges = bounds(members, scale);
    if (!edges) {
      return std::nullopt;
    }
    const auto& [lower, upper] = *edges;
    const double slope = upper.slope - lower.slope;
    if (!(slope > 0)) {
      break;
    }
    const double next = std::max(0.0, (target - (upper.constant - lower.constant)) / slope);
    if (!(next < scale)) {
      break;
    }
    scale = next;
  }
  return scale <= std::numeric_limits<float>::max() ? scale : 1.0;
}

bool VisualTextLength::addSpacing(std::span<const size_t> members, double target, double length) {
  if (!spend(members.size() * 2)) {
    return false;
  }
  const auto endsUnit = [&](size_t position) {
    return position + 1 == members.size() || members[position + 1] != members[position] + 1 ||
           !sameBlock(members[position], members[position + 1]);
  };
  size_t units = 0;
  for (size_t position = 0; position < members.size(); ++position) {
    units += endsUnit(position);
  }
  if (units < 2) {
    return true;
  }
  const double spacing = (target - length) / static_cast<double>(units - 1);
  for (size_t position = 0; position < members.size(); ++position) {
    const size_t next = members[position] + 1;
    if (endsUnit(position) && next < cells_.size()) {
      cells_[next].gap += spacing;
      cells_[next].fixedGap += spacing;
    }
  }
  return true;
}

void VisualTextLength::scaleCells(std::span<const size_t> members, double scale) {
  for (size_t position = 0; position < members.size(); ++position) {
    const size_t index = members[position];
    Cell& cell = cells_[index];
    if (position > 0 && members[position - 1] + 1 == index) {
      if (!sameBlock(index - 1, index)) {
        cell.value.gapScale *= scale;
      }
      cell.gap = gapBefore(index, /*inside=*/true).at(scale);
    }
    if (cell.block == kNoBlock) {
      cell.value.length *= scale;
      cell.value.scale *= scale;
    }
  }
}

bool VisualTextLength::adjust(std::span<const size_t> members, double target, LengthAdjust mode) {
  const std::optional<double> length = extent(members);
  if (!length) {
    return false;
  }
  if (*length > 0 && mode == LengthAdjust::Spacing) {
    if (!addSpacing(members, target, *length)) {
      return false;
    }
  } else if (*length > 0) {
    const std::optional<double> scale = scaleFor(members, target);
    if (!scale) {
      return false;
    }
    scaleCells(members, *scale);
  }
  for (const size_t member : members) {
    cells_[member].block = blocks_;
  }
  ++blocks_;
  return true;
}

std::vector<VisualLengthCell> VisualTextLength::place() const {
  std::vector<VisualLengthCell> result;
  result.reserve(cells_.size());
  double end = cells_.empty() ? 0.0 : cells_.front().value.start;
  for (const Cell& cell : cells_) {
    VisualLengthCell placed = cell.value;
    placed.addedGap = cell.fixedGap;
    if (!placed.absolute) {
      placed.start = end + cell.gap;
    }
    end = placed.start + placed.length;
    result.push_back(placed);
  }
  return result;
}

}  // namespace donner::svg
