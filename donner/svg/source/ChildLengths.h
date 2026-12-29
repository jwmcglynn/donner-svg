#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <vector>

#include "donner/base/EcsRegistry.h"

namespace donner::svg::source {

/**
 * The children of an element in order, with their lengths in the source. Every operation takes
 * logarithmic time on average, because the children are the nodes of a splay tree that has the sum
 * of the lengths for each of its subtrees.
 */
class ChildLengths {
public:
  /// Add \p child at the end. Its length can be unknown.
  void append(Entity child, std::optional<std::size_t> length);

  /// Add \p child in front of \p reference, or at the end if \p reference is not in the list.
  void insertBefore(Entity child, std::optional<std::size_t> length, Entity reference);

  /// Remove \p child, if it is in the list.
  void remove(Entity child);

  /// Add \p delta to the length of \p child, if it is in the list. Negative values wrap around.
  void addLength(Entity child, std::size_t delta);

  /// Length of the children in front of \p child, or of all if it is not in the list. This is
  /// `std::nullopt` if one of them has an unknown length.
  [[nodiscard]] std::optional<std::size_t> lengthBefore(Entity child);

  /// How often a node of the tree was moved.
  [[nodiscard]] std::uint64_t steps() const { return steps_; }

private:
  /// Index in \ref nodes_.
  using Index = std::size_t;
  static constexpr Index kNone = std::numeric_limits<Index>::max();

  /// Sum of lengths.
  struct Sum {
    std::size_t length = 0;   ///< Sum of the known lengths.
    std::size_t unknown = 0;  ///< Number of unknown lengths.
  };

  /// A child in the splay tree. A removed child stays as a node without a length.
  struct Node {
    Sum own;                                   ///< Length of the child.
    Sum total;                                 ///< Sum for the subtree of this node.
    Index parent = kNone;                      ///< Node above this one.
    std::array<Index, 2> sides{kNone, kNone};  ///< Subtrees in front of and behind this node.
  };

  Index addNode(Entity child, std::optional<std::size_t> length);
  [[nodiscard]] Sum totalOf(Index index) const;
  void updateTotal(Index index);
  /// Make \p child the subtree of \p parent on \p side.
  void attach(Index parent, std::size_t side, Index child);
  /// The side of its parent on which \p index is.
  [[nodiscard]] std::size_t sideOf(Index index) const;
  /// Exchange \p index with its parent, without a change of the order.
  void rotateUp(Index index);
  /// Make \p index the root of the tree.
  void moveToRoot(Index index);

  std::vector<Node> nodes_;
  std::unordered_map<Entity, Index> places_;
  Index root_ = kNone;
  std::uint64_t steps_ = 0;
};

}  // namespace donner::svg::source
