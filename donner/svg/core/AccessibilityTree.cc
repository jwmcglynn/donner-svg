#include "donner/svg/core/AccessibilityTree.h"

namespace donner::svg {

namespace {

void PrintNode(std::ostream& os, const AccessibilityNode& node) {
  os << node.role << " \"" << node.name << "\"";
  if (!node.elementId.empty()) {
    os << " #" << node.elementId;
  }
  if (!node.description.empty()) {
    os << " description=\"" << node.description << "\"";
  }
  if (node.focusable) {
    os << " focusable";
  }
  for (const AccessibilityAttribute& attribute : node.attributes) {
    os << " " << attribute.name << "=\"" << attribute.value << "\"";
    for (const std::size_t target : attribute.targets) {
      os << "->" << target;
    }
  }
  if (node.worldBounds) {
    os << " bounds=" << *node.worldBounds;
  }
}

}  // namespace

std::ostream& operator<<(std::ostream& os, const AccessibilityTree& tree) {
  std::vector<std::size_t> depths;
  depths.reserve(tree.nodes.size());
  for (const AccessibilityNode& node : tree.nodes) {
    depths.push_back(node.parent ? depths[*node.parent] + 1 : 0);
    os << std::string(depths.back() * 2, ' ');
    PrintNode(os, node);
    os << "\n";
  }
  if (!tree.complete) {
    os << "(incomplete)\n";
  }
  return os;
}

}  // namespace donner::svg
