#include "donner/svg/source/NodeLengths.h"

#include <vector>

#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"

namespace donner::svg::source {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;

bool HasNextXmlSourceSibling(const Registry& registry, Entity node) {
  for (Entity sibling = registry.get<TreeComponent>(node).nextSibling(); sibling != entt::null;
       sibling = registry.get<TreeComponent>(sibling).nextSibling()) {
    if (IsXmlSourceEntity(registry, sibling)) {
      return true;
    }
  }
  return false;
}

std::optional<std::size_t> ComputeOffsetWithinParent(const Registry& registry, Entity current,
                                                     const SourceNodeLengths& parentLengths) {
  const auto& curLengths = registry.get<SourceNodeLengths>(current);
  if (!HasNextXmlSourceSibling(registry, current) &&
      parentLengths.totalBytes >= parentLengths.closingTagBytes + curLengths.totalBytes) {
    return parentLengths.totalBytes - parentLengths.closingTagBytes - curLengths.totalBytes;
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

std::optional<std::size_t> ComputeStartOffset(const Registry& registry, Entity rootEntity,
                                              Entity node, std::size_t prologBytes) {
  if (!registry.valid(node) || !registry.all_of<SourceNodeLengths, TreeComponent>(node)) {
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
    const auto relOffset = ComputeOffsetWithinParent(registry, current, *parentLengths);
    if (!relOffset.has_value()) {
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

bool VerifySubtreeLengthSums(const Registry& registry, Entity node) {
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
    hasXmlChildren = true;
    if (!VerifySubtreeLengthSums(registry, child)) {
      return false;
    }
    childSum += registry.get<SourceNodeLengths>(child).totalBytes;
  }
  if (!hasXmlChildren) {
    return lengths->totalBytes >= lengths->openingTagBytes + lengths->closingTagBytes;
  }
  return lengths->totalBytes == lengths->openingTagBytes + childSum + lengths->closingTagBytes;
}

}  // namespace

bool IsXmlSourceEntity(const Registry& registry, Entity entity) {
  return entity != entt::null && registry.valid(entity) &&
         !registry.all_of<components::ShadowEntityComponent>(entity);
}

std::optional<SourceRange> ComputeNodeRange(const Registry& registry, Entity rootEntity,
                                            Entity node, std::size_t prologBytes) {
  const std::optional<std::size_t> start =
      ComputeStartOffset(registry, rootEntity, node, prologBytes);
  if (!start.has_value()) {
    return std::nullopt;
  }
  const auto& lengths = registry.get<SourceNodeLengths>(node);
  return SourceRange{FileOffset::Offset(*start), FileOffset::Offset(*start + lengths.totalBytes)};
}

std::optional<SourceRange> ComputeOpeningTagRange(const Registry& registry, Entity rootEntity,
                                                  Entity node, std::size_t prologBytes) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  if (lengths == nullptr || lengths->openingTagBytes == 0) {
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
  if (lengths == nullptr || lengths->closingTagBytes == 0) {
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
    const auto* nodeType = registry.try_get<xml::components::XMLNodeTypeComponent>(node);
    if (nodeType != nullptr && nodeType->type() == xml::XMLNode::Type::CData &&
        lengths->totalBytes >= 12) {
      return SourceRange{FileOffset::Offset(*start + 9),
                         FileOffset::Offset(*start + lengths->totalBytes - 3)};
    }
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

bool IsAttachedToRoot(const Registry& registry, Entity rootEntity, Entity node) {
  Entity current = node;
  while (current != entt::null) {
    if (!registry.valid(current) || !registry.all_of<SourceNodeLengths, TreeComponent>(current)) {
      return false;
    }
    if (current == rootEntity) {
      return true;
    }
    current = registry.get<TreeComponent>(current).parent();
  }
  return false;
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
    current = registry.get<TreeComponent>(current).parent();
  }
}

std::size_t SumChildrenBytes(const Registry& registry, Entity parent) {
  std::size_t total = 0;
  for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (const auto* lengths = registry.try_get<SourceNodeLengths>(child)) {
      total += lengths->totalBytes;
    }
  }
  return total;
}

bool VerifyNodeLengthSums(const Registry& registry, Entity rootEntity) {
  return rootEntity != entt::null && registry.valid(rootEntity) &&
         VerifySubtreeLengthSums(registry, rootEntity);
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
