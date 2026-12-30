#include "donner/svg/components/text/TextContentProjection.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"

namespace donner::svg::components {
namespace {

/// Give \p target the same position in the text as \p source.
void CopyChunkPosition(EntityHandle target, EntityHandle source) {
  if (const auto* position = source.try_get<TextChunkPositionComponent>()) {
    const TextChunkPositionComponent copy = *position;
    target.emplace_or_replace<TextChunkPositionComponent>(copy);
  } else {
    target.remove<TextChunkPositionComponent>();
  }
}

/// Leave one chunk between each pair of child elements, as after a parse.
void JoinAdjacentChunks(EntityHandle element, TextComponent& text) {
  SmallVector<RcString, 1> joined;
  std::size_t begin = 0;
  ForAllChildrenSplittingText(element, [&](EntityHandle child) {
    const std::size_t end = FirstChunkAfterChild(text, child, begin);
    joined.emplace_back(JoinTextChunks(text, begin, end));
    child.emplace_or_replace<TextChunkPositionComponent>(joined.size());
    begin = end;
  });
  joined.emplace_back(JoinTextChunks(text, begin, text.textChunks.size()));
  text.textChunks = std::move(joined);
  text.joinChunksAt = static_cast<std::uint32_t>(std::clamp<std::size_t>(
      2 * text.textChunks.size(), 16, std::numeric_limits<std::uint32_t>::max()));
}

/// Make the last chunk of \p element empty and return its index.
std::size_t StartEmptyChunk(EntityHandle element) {
  auto& text = element.get<TextComponent>();
  if (text.textChunks.empty() || !text.textChunks.back().empty()) {
    if (text.textChunks.size() >= text.joinChunksAt) {
      JoinAdjacentChunks(element, text);
    }
    text.textChunks.emplace_back(RcString());
  }
  return text.textChunks.size() - 1;
}

bool IsDirectTextNode(EntityHandle node) {
  const auto* type = node.try_get<xml::components::XMLNodeTypeComponent>();
  return type != nullptr &&
         (type->type() == xml::XMLNode::Type::Data || type->type() == xml::XMLNode::Type::CData);
}

/// The closest sibling after \p child that splits the text, or an invalid handle.
EntityHandle FindNextSplittingSibling(EntityHandle child, bool* hasDirectTextAfter) {
  Registry& registry = *child.registry();
  Entity sibling = child.get<donner::components::TreeComponent>().nextSibling();
  while (sibling != entt::null) {
    const EntityHandle handle(registry, sibling);
    if (SplitsDirectText(handle)) {
      return handle;
    }
    if (IsDirectTextNode(handle)) {
      *hasDirectTextAfter = true;
    }
    sibling = registry.get<donner::components::TreeComponent>(sibling).nextSibling();
  }
  return EntityHandle();
}

/// The closest sibling before \p child that splits the text, or an invalid handle.
EntityHandle FindPrevSplittingSibling(EntityHandle child, bool* hasDirectTextBefore) {
  Registry& registry = *child.registry();
  Entity sibling = child.get<donner::components::TreeComponent>().previousSibling();
  while (sibling != entt::null) {
    const EntityHandle handle(registry, sibling);
    if (SplitsDirectText(handle)) {
      return handle;
    }
    if (IsDirectTextNode(handle)) {
      *hasDirectTextBefore = true;
    }
    sibling = registry.get<donner::components::TreeComponent>(sibling).previousSibling();
  }
  return EntityHandle();
}

}  // namespace

void ProjectDirectText(TextComponent& text, EntityHandle element, std::size_t contentBytes) {
  std::string combined;
  combined.reserve(contentBytes);
  text.textChunks.clear();

  // Joining a whole chunk before storing it keeps many small text nodes linear.
  std::size_t chunkStart = 0;
  bool chunkHasText = false;
  const auto storeChunk = [&] {
    if (chunkHasText) {
      text.appendToLastChunk(std::string_view(combined).substr(chunkStart));
    }
    chunkStart = combined.size();
    chunkHasText = false;
  };

  donner::components::ForAllChildren(element, [&](EntityHandle child) {
    if (SplitsDirectText(child)) {
      storeChunk();
      text.beginChunkAfterChild();
      child.emplace_or_replace<TextChunkPositionComponent>(text.textChunks.size() - 1);
    } else if (IsDirectTextNode(child)) {
      const RcString value = TextNodeValue(child).value_or(RcString());
      combined.append(value.data(), value.size());
      chunkHasText = true;
    }
  });
  storeChunk();
  text.text = RcString(combined);
}

bool SplitsDirectText(EntityHandle child) {
  const auto* type = child.try_get<xml::components::XMLNodeTypeComponent>();
  return type == nullptr || type->type() == xml::XMLNode::Type::Element;
}

void CountPartsOverLimit(EntityHandle element, std::size_t maximumParts) {
  auto* mutations = element.registry()->ctx().find<donner::components::TreeMutationContext>();
  std::size_t parts = 0;
  donner::components::ForAllChildren(element, [&](EntityHandle child) {
    if (mutations != nullptr) {
      ++mutations->textSiblingsRead;
    }
    if (SplitsDirectText(child) || IsDirectTextNode(child)) {
      ++parts;
    }
  });
  if (parts > maximumParts) {
    element.emplace_or_replace<TextPartsOverLimitComponent>(parts);
  }
}

Entity NextChildSplittingText(Registry& registry, Entity node, bool fromParent) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(node);
  Entity cur = tree ? (fromParent ? tree->firstChild() : tree->nextSibling()) : entt::null;
  while (cur != entt::null) {
    if (SplitsDirectText(EntityHandle(registry, cur))) {
      return cur;
    }
    const auto* curTree = registry.try_get<donner::components::TreeComponent>(cur);
    cur = curTree ? curTree->nextSibling() : entt::null;
  }
  return entt::null;
}

void PlaceTextBeforeChildren(EntityHandle element) {
  const std::size_t end = StartEmptyChunk(element);
  ForAllChildrenSplittingText(element, [end](EntityHandle child) {
    child.emplace_or_replace<TextChunkPositionComponent>(end);
  });
}

bool SplitDirectTextAtInsertedChild(EntityHandle child) {
  Registry& registry = *child.registry();
  const auto& tree = child.get<donner::components::TreeComponent>();
  // INVARIANT: No position is used while the text has too many parts. \ref ProjectDirectText sets
  // all of them when the text comes back.
  if (!registry.all_of<TextComponent>(tree.parent()) || !SplitsDirectText(child) ||
      registry.all_of<TextPartsOverLimitComponent>(tree.parent())) {
    return true;
  }

  bool hasDirectTextAfter = false;
  if (const EntityHandle nextSplit = FindNextSplittingSibling(child, &hasDirectTextAfter);
      !hasDirectTextAfter) {
    if (nextSplit) {
      CopyChunkPosition(child, nextSplit);
    } else {
      child.emplace_or_replace<TextChunkPositionComponent>(
          StartEmptyChunk(EntityHandle(registry, tree.parent())));
    }
    return true;
  }

  bool hasDirectTextBefore = false;
  const EntityHandle prevSplit = FindPrevSplittingSibling(child, &hasDirectTextBefore);
  if (hasDirectTextBefore) {
    return false;
  }
  if (prevSplit) {
    CopyChunkPosition(child, prevSplit);
  } else {
    child.emplace_or_replace<TextChunkPositionComponent>(std::size_t(0));
  }
  return true;
}

bool SplitDirectTextAtReplacedChild(EntityHandle newChild, EntityHandle oldChild) {
  if (SplitsDirectText(newChild) && SplitsDirectText(oldChild)) {
    CopyChunkPosition(newChild, oldChild);
    return true;
  }
  return SplitDirectTextAtInsertedChild(newChild);
}

std::optional<RcString> TextNodeValue(EntityHandle node) {
  if (!IsDirectTextNode(node)) {
    return std::nullopt;
  }
  const std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(node);
  return xmlNode ? xmlNode->value() : std::nullopt;
}

std::string ReadTextContent(EntityHandle element, std::size_t* remainingWork) {
  using donner::components::TreeComponent;

  constexpr std::size_t kReadNodeWork = 16;
  Registry& registry = *element.registry();
  std::string result;
  std::vector<Entity> stack{element.get<TreeComponent>().firstChild()};
  while (!stack.empty()) {
    const Entity child = stack.back();
    stack.pop_back();
    if (child == entt::null) {
      continue;
    }
    const EntityHandle handle(registry, child);
    stack.push_back(handle.get<TreeComponent>().nextSibling());
    if (handle.all_of<ShadowEntityComponent>()) {
      continue;
    }
    const std::optional<RcString> value = TextNodeValue(handle);
    if (remainingWork != nullptr) {
      const std::size_t work = kReadNodeWork + (value ? value->size() : 0);
      if (work > *remainingWork) {
        *remainingWork = 0;
        break;
      }
      *remainingWork -= work;
    }
    if (value) {
      result.append(value->data(), value->size());
    } else if (SplitsDirectText(handle)) {
      stack.push_back(handle.get<TreeComponent>().firstChild());
    }
  }
  return result;
}

RcString JoinTextChunks(const TextComponent& text, std::size_t begin, std::size_t end) {
  if (begin >= end) {
    return RcString();
  }
  if (end - begin == 1) {
    return text.textChunks[begin];
  }

  std::string joined;
  for (std::size_t i = begin; i < end; ++i) {
    joined.append(text.textChunks[i].data(), text.textChunks[i].size());
  }
  return RcString(joined);
}

std::size_t FirstChunkAfterChild(const TextComponent& text, EntityHandle child,
                                 std::size_t previous) {
  const std::size_t chunkCount = text.textChunks.size();
  // A child without a position belongs to content that was rejected; the old text is still there.
  const auto* position = child.try_get<TextChunkPositionComponent>();
  return position ? std::clamp(position->firstChunkAfter, previous, chunkCount)
                  : std::min(previous + 1, chunkCount);
}

}  // namespace donner::svg::components

DONNER_INSTANTIATE_ECS_STORAGE(::donner::svg::components::TextComponent)
