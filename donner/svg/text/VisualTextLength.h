#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/core/LengthAdjust.h"

namespace donner::svg {

/// One typographic character on the inline axis, as an advance cell.
struct VisualLengthCell {
  double start = 0;       ///< Smaller inline edge.
  double length = 0;      ///< Advance of the cell.
  bool absolute = false;  ///< Whether an authored position fixes the start.
  double scale = 1;       ///< Stretch that `lengthAdjust="spacingAndGlyphs"` applied.
  double gapScale = 1;    ///< Stretch of the distance from the previous cell.
  double addedGap = 0;    ///< Distance from the previous cell that `lengthAdjust="spacing"` added.
};

/**
 * Applies `textLength` to reordered text.
 *
 * An element owns any set of cells, which reordering can split into several islands and which
 * negative shifts can make overlap. Its length is the distance between the outer edges of its
 * cells. Adjust an element after its descendants: from then on the cells of an adjusted element
 * keep their size, and those of one island keep their distances. Cells of other elements between
 * the islands keep their size too, and `spacingAndGlyphs` leaves the gaps around them alone. Text
 * after the element moves with its end, up to the next absolute position.
 *
 * @see https://www.w3.org/TR/SVG2/text.html#TextLayoutAlgorithm
 */
class VisualTextLength {
public:
  /**
   * @param cells Cells of the whole text, in visual order.
   * @param work Remaining number of cell visits, which the object reduces.
   */
  VisualTextLength(std::span<const VisualLengthCell> cells, size_t& work UTILS_LIFETIME_BOUND);

  /**
   * Returns the distance between the outer edges of an element's cells.
   *
   * @param members Indices of the element's cells, in increasing order and not empty.
   * @return The length, or `std::nullopt` once the work limit is exceeded.
   */
  std::optional<double> extent(std::span<const size_t> members);

  /**
   * Gives an element a length. `spacing` adds the same distance between its characters and also
   * after the last one, as browsers do. Text without anything to adjust keeps its length.
   *
   * @param members Indices of the element's cells, in increasing order and not empty.
   * @param target New length, at least zero.
   * @param mode How to reach it.
   * @return False once the work limit is exceeded.
   */
  bool adjust(std::span<const size_t> members, double target, LengthAdjust mode);

  /// Returns all cells at their final position.
  std::vector<VisualLengthCell> place() const;

private:
  static constexpr size_t kNoBlock = static_cast<size_t>(-1);

  /// A cell relative to the one before it, so that later cells follow every adjustment.
  struct Cell {
    VisualLengthCell value;
    double gap = 0;           ///< Distance from the end of the previous cell.
    double fixedGap = 0;      ///< Part of \ref gap that spacing added, which is never scaled.
    size_t block = kNoBlock;  ///< Outermost adjusted element that owns the cell.
  };

  /// A length `constant + slope * scale`.
  struct Linear {
    double constant = 0;
    double slope = 0;

    double at(double scale) const { return constant + slope * scale; }
    Linear operator+(const Linear& other) const {
      return {constant + other.constant, slope + other.slope};
    }
  };

  bool spend(size_t visits);
  bool sameBlock(size_t first, size_t second) const;
  /// The distance from the end of the previous cell. It takes a scale when both cells are \p inside
  /// the element that is adjusted, unless one adjusted descendant owns them.
  Linear gapBefore(size_t index, bool inside) const;
  /// The advance of a cell, which takes a scale when it is \p inside the element that is adjusted
  /// and no adjusted descendant owns it.
  Linear lengthOf(size_t index, bool inside) const;
  std::optional<double> startOf(size_t index);

  /// Calls \p fn with both edges of every member, relative to the start of the first one, when the
  /// cells and gaps that are still adjustable take a scale. Returns false over the work limit.
  template <typename Fn>
  bool visit(std::span<const size_t> members, const Fn& fn);

  /// The lower and upper edge that bound \p members at \p scale, which may be infinite.
  std::optional<std::pair<Linear, Linear>> bounds(std::span<const size_t> members, double scale);
  std::optional<double> scaleFor(std::span<const size_t> members, double target);

  bool addSpacing(std::span<const size_t> members, double target, double length);
  void scaleCells(std::span<const size_t> members, double scale);

  std::vector<Cell> cells_;
  size_t& work_;
  size_t blocks_ = 0;
};

}  // namespace donner::svg
