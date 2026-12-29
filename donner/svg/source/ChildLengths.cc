#include "donner/svg/source/ChildLengths.h"

namespace donner::svg::source {
namespace {

/// Indexes of `Node::sides`.
constexpr std::size_t kFront = 0;
constexpr std::size_t kBehind = 1;

}  // namespace

void ChildLengths::append(Entity child, std::optional<std::size_t> length) {
  remove(child);
  const Index index = addNode(child, length);
  attach(index, kFront, root_);
  updateTotal(index);
  root_ = index;
}

void ChildLengths::insertBefore(Entity child, std::optional<std::size_t> length, Entity reference) {
  remove(child);
  const auto it = places_.find(reference);
  if (it == places_.end()) {
    append(child, length);
    return;
  }
  const Index behind = it->second;
  moveToRoot(behind);
  const Index index = addNode(child, length);
  attach(index, kFront, nodes_[behind].sides[kFront]);
  updateTotal(index);
  attach(behind, kFront, index);
  updateTotal(behind);
}

void ChildLengths::remove(Entity child) {
  const auto it = places_.find(child);
  if (it == places_.end()) {
    return;
  }
  moveToRoot(it->second);
  nodes_[it->second].own = Sum();
  updateTotal(it->second);
  places_.erase(it);
}

void ChildLengths::addLength(Entity child, std::size_t delta) {
  if (const auto it = places_.find(child); it != places_.end()) {
    moveToRoot(it->second);
    nodes_[it->second].own.length += delta;
    updateTotal(it->second);
  }
}

std::optional<std::size_t> ChildLengths::lengthBefore(Entity child) {
  Sum sum = totalOf(root_);
  if (const auto it = places_.find(child); it != places_.end()) {
    moveToRoot(it->second);
    sum = totalOf(nodes_[it->second].sides[kFront]);
  }
  return sum.unknown == 0 ? std::make_optional(sum.length) : std::nullopt;
}

ChildLengths::Index ChildLengths::addNode(Entity child, std::optional<std::size_t> length) {
  const Index index = nodes_.size();
  const Sum own{.length = length.value_or(0), .unknown = length.has_value() ? 0u : 1u};
  nodes_.push_back(Node{.own = own, .total = own});
  places_.insert_or_assign(child, index);
  return index;
}

ChildLengths::Sum ChildLengths::totalOf(Index index) const {
  return index != kNone ? nodes_[index].total : Sum();
}

void ChildLengths::updateTotal(Index index) {
  Node& node = nodes_[index];
  const Sum front = totalOf(node.sides[kFront]);
  const Sum behind = totalOf(node.sides[kBehind]);
  node.total = Sum{.length = front.length + node.own.length + behind.length,
                   .unknown = front.unknown + node.own.unknown + behind.unknown};
}

void ChildLengths::attach(Index parent, std::size_t side, Index child) {
  nodes_[parent].sides[side] = child;
  if (child != kNone) {
    nodes_[child].parent = parent;
  }
}

std::size_t ChildLengths::sideOf(Index index) const {
  return nodes_[nodes_[index].parent].sides[kFront] == index ? kFront : kBehind;
}

void ChildLengths::rotateUp(Index index) {
  ++steps_;
  const Index parent = nodes_[index].parent;
  const Index grandparent = nodes_[parent].parent;
  const std::size_t side = sideOf(index);
  if (grandparent != kNone) {
    attach(grandparent, sideOf(parent), index);
  } else {
    nodes_[index].parent = kNone;
  }
  attach(parent, side, nodes_[index].sides[1 - side]);
  attach(index, 1 - side, parent);
  updateTotal(parent);
  updateTotal(index);
}

void ChildLengths::moveToRoot(Index index) {
  while (nodes_[index].parent != kNone) {
    const Index parent = nodes_[index].parent;
    if (nodes_[parent].parent != kNone) {
      // INVARIANT: If both are on the same side, the parent goes first. This halves the depth of
      // the nodes on the way, which makes the average time logarithmic.
      rotateUp(sideOf(index) == sideOf(parent) ? parent : index);
    }
    rotateUp(index);
  }
  root_ = index;
}

}  // namespace donner::svg::source
