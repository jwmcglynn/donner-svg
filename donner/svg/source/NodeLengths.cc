#include "donner/svg/source/NodeLengths.h"

#include <algorithm>
#include <vector>

#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"

namespace donner::svg::source {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;

constexpr std::uint32_t kChildBlockTarget = 64;
constexpr std::uint32_t kChildBlockMax = 128;

bool HasNextXmlSourceSibling(const Registry& registry, Entity node) {
  for (Entity sibling = registry.get<TreeComponent>(node).nextSibling(); sibling != entt::null;
       sibling = registry.get<TreeComponent>(sibling).nextSibling()) {
    if (IsXmlSourceEntity(registry, sibling)) {
      return true;
    }
  }
  return false;
}

Entity FirstXmlSourceChild(const Registry& registry, Entity parent) {
  for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (IsXmlSourceEntity(registry, child)) {
      return child;
    }
  }
  return entt::null;
}

Entity AdvanceXmlSourceSiblings(const Registry& registry, Entity start, std::uint32_t steps) {
  Entity cur = start;
  std::uint32_t moved = 0;
  while (cur != entt::null && moved < steps) {
    cur = registry.get<TreeComponent>(cur).nextSibling();
    if (cur != entt::null && IsXmlSourceEntity(registry, cur)) {
      ++moved;
    }
  }
  return cur;
}

std::vector<ChildByteBlock> BuildBlocksInRange(Registry& registry, Entity startEntity,
                                               Entity endEntity) {
  std::vector<ChildByteBlock> built;
  ChildByteBlock current;
  for (Entity cur = startEntity; cur != entt::null && cur != endEntity;
       cur = registry.get<TreeComponent>(cur).nextSibling()) {
    if (!IsXmlSourceEntity(registry, cur)) {
      continue;
    }
    auto* lengths = registry.try_get<SourceNodeLengths>(cur);
    if (lengths == nullptr) {
      return {};
    }
    lengths->isBlockHead = false;
    if (current.count == kChildBlockTarget) {
      built.push_back(current);
      current = ChildByteBlock{};
    }
    if (current.count == 0) {
      current.head = cur;
      lengths->isBlockHead = true;
    }
    current.sumBytes += lengths->totalBytes;
    ++current.count;
  }
  if (current.count > 0) {
    built.push_back(current);
  }
  return built;
}

void BuildChildByteBlocks(Registry& registry, Entity parent) {
  InvalidateChildByteBlocks(registry, parent);
  const Entity first = FirstXmlSourceChild(registry, parent);
  std::vector<ChildByteBlock> blocks = BuildBlocksInRange(registry, first, entt::null);
  if (blocks.size() > 1) {
    registry.emplace_or_replace<ChildByteBlocks>(parent, ChildByteBlocks{std::move(blocks)});
  } else if (blocks.size() == 1 && registry.valid(blocks[0].head)) {
    if (auto* lengths = registry.try_get<SourceNodeLengths>(blocks[0].head)) {
      lengths->isBlockHead = false;
    }
  }
}

struct BlockWalkResult {
  Entity head = entt::null;
  std::size_t intraBlockBytes = 0;
  bool valid = false;
};

BlockWalkResult WalkBackToBlockHead(const Registry& registry, Entity current) {
  const auto* curLengths = registry.try_get<SourceNodeLengths>(current);
  if (curLengths == nullptr) {
    return {};
  }
  if (curLengths->isBlockHead) {
    return BlockWalkResult{.head = current, .intraBlockBytes = 0, .valid = true};
  }
  std::size_t intraBytes = 0;
  for (Entity sibling = registry.get<TreeComponent>(current).previousSibling();
       sibling != entt::null; sibling = registry.get<TreeComponent>(sibling).previousSibling()) {
    if (!IsXmlSourceEntity(registry, sibling)) {
      continue;
    }
    const auto* sibLengths = registry.try_get<SourceNodeLengths>(sibling);
    if (sibLengths == nullptr) {
      return {};
    }
    intraBytes += sibLengths->totalBytes;
    if (sibLengths->isBlockHead) {
      return BlockWalkResult{.head = sibling, .intraBlockBytes = intraBytes, .valid = true};
    }
  }
  return {};
}

std::optional<std::size_t> ComputeIndexedOffset(const Registry& registry, Entity parent,
                                                const SourceNodeLengths& parentLengths,
                                                Entity current) {
  const auto* cbb = registry.try_get<ChildByteBlocks>(parent);
  if (cbb == nullptr) {
    return std::nullopt;
  }
  const BlockWalkResult walk = WalkBackToBlockHead(registry, current);
  if (!walk.valid) {
    return std::nullopt;
  }
  std::size_t prefixBytes = 0;
  for (const ChildByteBlock& block : cbb->blocks) {
    if (block.head == walk.head) {
      return parentLengths.openingTagBytes + prefixBytes + walk.intraBlockBytes;
    }
    prefixBytes += block.sumBytes;
  }
  return std::nullopt;
}

/// Whether \p childBytes at \p offset are between the tags of a parent with \p parentLengths.
bool FitsIntoParent(const SourceNodeLengths& parentLengths, std::size_t offset,
                    std::size_t childBytes) {
  if (!parentLengths.tagsFit() || offset < parentLengths.openingTagBytes) {
    return false;
  }
  const std::size_t contentEnd = parentLengths.totalBytes - parentLengths.closingTagBytes;
  return offset <= contentEnd && childBytes <= contentEnd - offset;
}

std::optional<std::size_t> ComputeStartOffset(const Registry& registry, Entity rootEntity,
                                              Entity node, std::size_t prologBytes) {
  if (!registry.valid(node) || !registry.all_of<SourceNodeLengths, TreeComponent>(node) ||
      !registry.get<SourceNodeLengths>(node).tagsFit()) {
    return std::nullopt;
  }
  std::size_t offset = prologBytes;
  Entity current = node;
  while (true) {
    if (current == rootEntity) {
      return offset;
    }
    const Entity parent = registry.get<TreeComponent>(current).parent();
    if (parent == entt::null || !registry.valid(parent)) {
      return std::nullopt;
    }
    const auto* parentLengths = registry.try_get<SourceNodeLengths>(parent);
    if (parentLengths == nullptr) {
      return std::nullopt;
    }
    const auto relOffset = ComputeOffsetWithinParent(registry, parent, *parentLengths, current);
    if (!relOffset.has_value() ||
        !FitsIntoParent(*parentLengths, *relOffset,
                        registry.get<SourceNodeLengths>(current).totalBytes)) {
      return std::nullopt;
    }
    offset += *relOffset;
    current = parent;
  }
}

void RecordBinding(std::unordered_map<std::string, std::string>& bindings,
                   const xml::XMLQualifiedNameRef& attrName, const RcString& value) {
  if (attrName.namespacePrefix.empty() && attrName.name == "xmlns") {
    bindings.try_emplace("", std::string(value));
    return;
  }
  if (attrName.namespacePrefix == "xmlns" && !attrName.name.empty()) {
    bindings.try_emplace(std::string(attrName.name), std::string(value));
    return;
  }
  if (attrName.namespacePrefix.empty() && std::string_view(attrName.name).starts_with("xmlns:")) {
    bindings.try_emplace(std::string(std::string_view(attrName.name).substr(6)),
                         std::string(value));
  }
}

bool VerifyOneBlock(const Registry& registry, const ChildByteBlock& block, Entity& cur) {
  if (block.count == 0 || cur != block.head) {
    return false;
  }
  std::size_t sum = 0;
  for (std::uint32_t i = 0; i < block.count; ++i) {
    if (cur == entt::null) {
      return false;
    }
    const auto& lengths = registry.get<SourceNodeLengths>(cur);
    if (lengths.isBlockHead != (i == 0)) {
      return false;
    }
    sum += lengths.totalBytes;
    cur = AdvanceXmlSourceSiblings(registry, cur, 1);
  }
  return sum == block.sumBytes;
}

bool VerifyParentChildByteBlocks(const Registry& registry, Entity parent) {
  const auto* cbb = registry.try_get<ChildByteBlocks>(parent);
  if (cbb == nullptr) {
    return true;
  }
  Entity cur = FirstXmlSourceChild(registry, parent);
  for (const ChildByteBlock& block : cbb->blocks) {
    if (!VerifyOneBlock(registry, block, cur)) {
      return false;
    }
  }
  return cur == entt::null;
}

/// Whether the length of \p node is the sum of its tags and its children, which go to \p children.
bool VerifyLengthSum(const Registry& registry, Entity node, std::vector<Entity>& children) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  const auto* tree = registry.try_get<TreeComponent>(node);
  if (lengths == nullptr || tree == nullptr) {
    return false;
  }
  std::size_t childSum = 0;
  bool hasXmlChildren = false;
  for (Entity child = tree->firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (!IsXmlSourceEntity(registry, child)) {
      continue;
    }
    const auto* childLengths = registry.try_get<SourceNodeLengths>(child);
    if (childLengths == nullptr) {
      return false;
    }
    hasXmlChildren = true;
    childSum += childLengths->totalBytes;
    children.push_back(child);
  }
  if (!VerifyParentChildByteBlocks(registry, node)) {
    return false;
  }
  if (lengths->fromEntityExpansion) {
    return lengths->openingTagBytes == 0 && lengths->closingTagBytes == 0;
  }
  if (!hasXmlChildren) {
    return lengths->totalBytes >= lengths->openingTagBytes + lengths->closingTagBytes;
  }
  return lengths->totalBytes == lengths->openingTagBytes + childSum + lengths->closingTagBytes;
}

bool VerifySubtreeLengthSums(const Registry& registry, Entity root) {
  std::vector<Entity> pending{root};
  while (!pending.empty()) {
    const Entity node = pending.back();
    pending.pop_back();
    if (!VerifyLengthSum(registry, node, pending)) {
      return false;
    }
  }
  return true;
}

void ApplyBlockDelta(ChildByteBlock& block, std::ptrdiff_t delta) {
  if (delta >= 0) {
    block.sumBytes += static_cast<std::size_t>(delta);
  } else {
    const std::size_t sub = static_cast<std::size_t>(-delta);
    block.sumBytes = block.sumBytes >= sub ? block.sumBytes - sub : 0;
  }
}

}  // namespace

bool IsXmlSourceEntity(const Registry& registry, Entity entity) {
  return entity != entt::null && registry.valid(entity) &&
         !registry.all_of<components::ShadowEntityComponent>(entity);
}

std::optional<std::size_t> ComputeOffsetWithinParent(const Registry& registry, Entity parent,
                                                     const SourceNodeLengths& parentLengths,
                                                     Entity current) {
  const auto& curLengths = registry.get<SourceNodeLengths>(current);
  if (!HasNextXmlSourceSibling(registry, current) &&
      parentLengths.totalBytes >= parentLengths.closingTagBytes + curLengths.totalBytes) {
    return parentLengths.totalBytes - parentLengths.closingTagBytes - curLengths.totalBytes;
  }
  if (registry.all_of<ChildByteBlocks>(parent)) {
    if (const auto indexed = ComputeIndexedOffset(registry, parent, parentLengths, current)) {
      return indexed;
    }
  }
  std::size_t offset = parentLengths.openingTagBytes;
  for (Entity sibling = registry.get<TreeComponent>(current).previousSibling();
       sibling != entt::null; sibling = registry.get<TreeComponent>(sibling).previousSibling()) {
    if (!IsXmlSourceEntity(registry, sibling)) {
      continue;
    }
    const auto* siblingLengths = registry.try_get<SourceNodeLengths>(sibling);
    if (siblingLengths == nullptr) {
      return std::nullopt;
    }
    offset += siblingLengths->totalBytes;
  }
  return offset;
}

void ClearAllChildByteBlocks(Registry& registry) {
  for (auto view = registry.view<ChildByteBlocks>(); auto entity : view) {
    for (const ChildByteBlock& block : view.get<ChildByteBlocks>(entity).blocks) {
      if (registry.valid(block.head)) {
        if (auto* lengths = registry.try_get<SourceNodeLengths>(block.head)) {
          lengths->isBlockHead = false;
        }
      }
    }
  }
  registry.clear<ChildByteBlocks>();
}

void InvalidateChildByteBlocks(Registry& registry, Entity parent) {
  if (parent == entt::null || !registry.valid(parent)) {
    return;
  }
  auto* cbb = registry.try_get<ChildByteBlocks>(parent);
  if (cbb == nullptr) {
    return;
  }
  for (const ChildByteBlock& block : cbb->blocks) {
    if (registry.valid(block.head)) {
      if (auto* lengths = registry.try_get<SourceNodeLengths>(block.head)) {
        lengths->isBlockHead = false;
      }
    }
  }
  registry.remove<ChildByteBlocks>(parent);
}

void EnsureChildByteBlocksForWideParent(Registry& registry, Entity parent) {
  if (parent == entt::null || !registry.valid(parent) || registry.all_of<ChildByteBlocks>(parent)) {
    return;
  }
  std::uint32_t count = 0;
  for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (IsXmlSourceEntity(registry, child) && ++count >= kChildBlockMax) {
      BuildChildByteBlocks(registry, parent);
      return;
    }
  }
}

std::optional<std::size_t> FindChildBlockIndex(const Registry& registry, Entity parent,
                                               Entity childInParent) {
  const auto* cbb = registry.try_get<ChildByteBlocks>(parent);
  if (cbb == nullptr || childInParent == entt::null || !registry.valid(childInParent)) {
    return std::nullopt;
  }
  const BlockWalkResult walk = WalkBackToBlockHead(registry, childInParent);
  if (!walk.valid) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < cbb->blocks.size(); ++i) {
    if (cbb->blocks[i].head == walk.head) {
      return i;
    }
  }
  return std::nullopt;
}

void RechunkDirtyChildBlocks(Registry& registry, Entity parent, std::size_t bMin,
                             std::size_t bMax) {
  auto* cbb = registry.try_get<ChildByteBlocks>(parent);
  if (cbb == nullptr || cbb->blocks.empty()) {
    return;
  }
  if (bMin > bMax || bMax >= cbb->blocks.size()) {
    InvalidateChildByteBlocks(registry, parent);
    return;
  }
  for (std::size_t i = bMin; i <= bMax; ++i) {
    if (registry.valid(cbb->blocks[i].head)) {
      if (auto* lengths = registry.try_get<SourceNodeLengths>(cbb->blocks[i].head)) {
        lengths->isBlockHead = false;
      }
    }
  }
  const Entity startEntity = bMin == 0
                                 ? FirstXmlSourceChild(registry, parent)
                                 : AdvanceXmlSourceSiblings(registry, cbb->blocks[bMin - 1].head,
                                                            cbb->blocks[bMin - 1].count);
  const Entity endEntity =
      (bMax + 1 < cbb->blocks.size()) ? cbb->blocks[bMax + 1].head : entt::null;
  std::vector<ChildByteBlock> replacement = BuildBlocksInRange(registry, startEntity, endEntity);
  auto eraseBegin = cbb->blocks.begin() + static_cast<std::ptrdiff_t>(bMin);
  auto eraseEnd = cbb->blocks.begin() + static_cast<std::ptrdiff_t>(bMax + 1);
  auto insertPos = cbb->blocks.erase(eraseBegin, eraseEnd);
  cbb->blocks.insert(insertPos, replacement.begin(), replacement.end());
  if (cbb->blocks.size() <= 1) {
    InvalidateChildByteBlocks(registry, parent);
  }
}

std::optional<SourceRange> ComputeNodeRange(const Registry& registry, Entity rootEntity,
                                            Entity node, std::size_t prologBytes) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  if (lengths == nullptr || lengths->fromEntityExpansion) {
    return std::nullopt;
  }
  const std::optional<std::size_t> start =
      ComputeStartOffset(registry, rootEntity, node, prologBytes);
  if (!start.has_value()) {
    return std::nullopt;
  }
  return SourceRange{FileOffset::Offset(*start), FileOffset::Offset(*start + lengths->totalBytes)};
}

std::optional<SourceRange> ComputeOpeningTagRange(const Registry& registry, Entity rootEntity,
                                                  Entity node, std::size_t prologBytes) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  if (lengths == nullptr || lengths->fromEntityExpansion || lengths->openingTagBytes == 0) {
    return std::nullopt;
  }
  const std::optional<std::size_t> start =
      ComputeStartOffset(registry, rootEntity, node, prologBytes);
  if (!start.has_value()) {
    return std::nullopt;
  }
  return SourceRange{FileOffset::Offset(*start),
                     FileOffset::Offset(*start + lengths->openingTagBytes)};
}

std::optional<SourceRange> ComputeClosingTagRange(const Registry& registry, Entity rootEntity,
                                                  Entity node, std::size_t prologBytes) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  if (lengths == nullptr || lengths->fromEntityExpansion || lengths->closingTagBytes == 0) {
    return std::nullopt;
  }
  const std::optional<std::size_t> start =
      ComputeStartOffset(registry, rootEntity, node, prologBytes);
  if (!start.has_value()) {
    return std::nullopt;
  }
  const std::size_t end = *start + lengths->totalBytes;
  return SourceRange{FileOffset::Offset(end - lengths->closingTagBytes), FileOffset::Offset(end)};
}

std::optional<SourceRange> ComputeValueRange(const Registry& registry, Entity rootEntity,
                                             Entity node, std::size_t prologBytes) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  if (lengths == nullptr) {
    return std::nullopt;
  }
  const std::optional<std::size_t> start =
      ComputeStartOffset(registry, rootEntity, node, prologBytes);
  if (!start.has_value()) {
    return std::nullopt;
  }
  if (lengths->openingTagBytes == 0) {
    return SourceRange{FileOffset::Offset(*start),
                       FileOffset::Offset(*start + lengths->totalBytes)};
  }
  if (lengths->closingTagBytes == 0) {
    return std::nullopt;
  }
  const std::size_t innerStart = *start + lengths->openingTagBytes;
  const std::size_t innerEnd = *start + lengths->totalBytes - lengths->closingTagBytes;
  return SourceRange{FileOffset::Offset(innerStart), FileOffset::Offset(innerEnd)};
}

void AddTotalBytesDelta(Registry& registry, Entity rootEntity, Entity node, std::ptrdiff_t delta) {
  if (delta == 0) {
    return;
  }
  Entity current = node;
  while (current != entt::null && registry.valid(current)) {
    if (auto* lengths = registry.try_get<SourceNodeLengths>(current)) {
      if (delta >= 0) {
        lengths->totalBytes += static_cast<std::size_t>(delta);
      } else {
        const std::size_t sub = static_cast<std::size_t>(-delta);
        lengths->totalBytes = lengths->totalBytes >= sub ? lengths->totalBytes - sub : 0;
      }
    }
    if (current == rootEntity) {
      return;
    }
    const Entity parent = registry.get<TreeComponent>(current).parent();
    if (parent != entt::null && registry.all_of<ChildByteBlocks>(parent)) {
      if (const auto idx = FindChildBlockIndex(registry, parent, current)) {
        ApplyBlockDelta(registry.get<ChildByteBlocks>(parent).blocks[*idx], delta);
      } else {
        InvalidateChildByteBlocks(registry, parent);
      }
    }
    current = parent;
  }
}

namespace {

/// Take \p bytes from \p remaining, unless there are fewer.
bool TakeBytes(std::size_t& remaining, std::size_t bytes) {
  if (bytes > remaining) {
    return false;
  }
  remaining -= bytes;
  return true;
}

/// Whether the direct XML children of \p parent need exactly \p contentBytes. Without children, any
/// number is right, because an entity can expand to nothing.
bool ChildrenFillContent(const Registry& registry, Entity parent, const TreeComponent& tree,
                         std::size_t contentBytes) {
  std::size_t remaining = contentBytes;
  if (const auto* index = registry.try_get<ChildByteBlocks>(parent);
      index != nullptr && !index->blocks.empty()) {
    return std::ranges::all_of(index->blocks,
                               [&remaining](const ChildByteBlock& block) {
                                 return TakeBytes(remaining, block.sumBytes);
                               }) &&
           remaining == 0;
  }
  bool hasXmlChildren = false;
  for (Entity child = tree.firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (!IsXmlSourceEntity(registry, child)) {
      continue;
    }
    const auto* childLengths = registry.try_get<SourceNodeLengths>(child);
    if (childLengths == nullptr || !TakeBytes(remaining, childLengths->totalBytes)) {
      return false;
    }
    hasXmlChildren = true;
  }
  return !hasXmlChildren || remaining == 0;
}

}  // namespace

bool VerifyNodeLengthSums(const Registry& registry, Entity rootEntity) {
  return rootEntity != entt::null && registry.valid(rootEntity) &&
         VerifySubtreeLengthSums(registry, rootEntity);
}

bool VerifyDirectChildLengthSum(const Registry& registry, Entity parent) {
  if (parent == entt::null || !registry.valid(parent)) {
    return false;
  }
  const auto* lengths = registry.try_get<SourceNodeLengths>(parent);
  const auto* tree = registry.try_get<TreeComponent>(parent);
  if (lengths == nullptr || tree == nullptr) {
    return false;
  }
  if (lengths->fromEntityExpansion) {
    return lengths->openingTagBytes == 0 && lengths->closingTagBytes == 0;
  }
  return lengths->tagsFit() &&
         ChildrenFillContent(registry, parent, *tree, lengths->contentBytes());
}

std::unordered_map<std::string, std::string> CollectNamespaceBindings(const Registry& registry,
                                                                      Entity node) {
  std::unordered_map<std::string, std::string> bindings;
  Entity current = node;
  while (current != entt::null && registry.valid(current)) {
    if (const auto* attrs = registry.try_get<AttributesComponent>(current)) {
      for (const xml::XMLQualifiedNameRef& attrName : attrs->attributes()) {
        if (const std::optional<RcString> value = attrs->getAttribute(attrName)) {
          RecordBinding(bindings, attrName, *value);
        }
      }
    }
    current = registry.get<TreeComponent>(current).parent();
  }
  return bindings;
}

}  // namespace donner::svg::source
