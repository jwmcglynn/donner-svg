#include "donner/base/xml/components/TreeObserver.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"

namespace donner::components {

TreeChange TreeChange::SetAttribute(EntityHandle node, const xml::XMLQualifiedNameRef& name,
                                    const RcString& value, bool markSettledTransformPaint) {
  return TreeChange{
      .kind = TreeChangeKind::SetAttribute,
      .node = node,
      .attributeName = xml::XMLQualifiedName(RcString(name.namespacePrefix), RcString(name.name)),
      .value = value,
      .markSettledTransformPaint = markSettledTransformPaint,
  };
}

TreeChange TreeChange::RemoveAttribute(EntityHandle node, const xml::XMLQualifiedNameRef& name) {
  return TreeChange{
      .kind = TreeChangeKind::RemoveAttribute,
      .node = node,
      .attributeName = xml::XMLQualifiedName(RcString(name.namespacePrefix), RcString(name.name)),
  };
}

TreeChange TreeChange::InsertNode(EntityHandle parent, EntityHandle child, EntityHandle reference) {
  return TreeChange{
      .kind = TreeChangeKind::InsertNode,
      .node = parent,
      .child = child,
      .reference = reference,
  };
}

TreeChange TreeChange::RemoveNode(EntityHandle parent, EntityHandle child) {
  return TreeChange{
      .kind = TreeChangeKind::RemoveNode,
      .node = parent,
      .child = child,
  };
}

TreeChange TreeChange::ReplaceText(EntityHandle node, const RcString& value) {
  return TreeChange{
      .kind = TreeChangeKind::ReplaceText,
      .node = node,
      .value = value,
  };
}

TreeChange TreeChange::ReplaceElementKeepingChildren(EntityHandle oldElement,
                                                     EntityHandle newElement) {
  return TreeChange{
      .kind = TreeChangeKind::ReplaceElementKeepingChildren,
      .node = oldElement,
      .child = newElement,
  };
}

namespace {

Unexpected<DomError> MakeDomError(DomErrorType type, std::string_view message) {
  return Unexpected(DomError{type, RcString(message)});
}

Unexpected<TreeChangeError> MakeLimitError(DiagnosticKind limit, std::string_view message) {
  return Unexpected(
      TreeChangeError{.error = {DomErrorType::OperationError, RcString(message)}, .kind = limit});
}

bool DecodeUtf8LeadByte(unsigned char b0, std::size_t& len, std::uint32_t& cp,
                        std::uint32_t& minCp) {
  if ((b0 & 0xE0) == 0xC0) {
    len = 2;
    cp = b0 & 0x1F;
    minCp = 0x80;
    return true;
  }
  if ((b0 & 0xF0) == 0xE0) {
    len = 3;
    cp = b0 & 0x0F;
    minCp = 0x800;
    return true;
  }
  if ((b0 & 0xF8) == 0xF0) {
    len = 4;
    cp = b0 & 0x07;
    minCp = 0x10000;
    return true;
  }
  return false;
}

bool DecodeUtf8Codepoint(std::string_view text, std::size_t& pos, std::uint32_t& out) {
  if (pos >= text.size()) {
    return false;
  }
  const auto b0 = static_cast<unsigned char>(text[pos]);
  if (b0 < 0x80) {
    out = b0;
    ++pos;
    return true;
  }
  std::size_t len = 0;
  std::uint32_t cp = 0;
  std::uint32_t minCp = 0;
  if (!DecodeUtf8LeadByte(b0, len, cp, minCp) || pos + len > text.size()) {
    return false;
  }
  for (std::size_t i = 1; i < len; ++i) {
    const auto bx = static_cast<unsigned char>(text[pos + i]);
    if ((bx & 0xC0) != 0x80) {
      return false;
    }
    cp = (cp << 6) | (bx & 0x3F);
  }
  if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    return false;
  }
  pos += len;
  out = cp;
  return true;
}

bool IsXmlNameStartCharNoColon(std::uint32_t cp) {
  static constexpr std::pair<std::uint32_t, std::uint32_t> kRanges[] = {
      {'A', 'Z'},       {'_', '_'},       {'a', 'z'},       {0xC0, 0xD6},     {0xD8, 0xF6},
      {0xF8, 0x2FF},    {0x370, 0x37D},   {0x37F, 0x1FFF},  {0x200C, 0x200D}, {0x2070, 0x218F},
      {0x2C00, 0x2FEF}, {0x3001, 0xD7FF}, {0xF900, 0xFDCF}, {0xFDF0, 0xFFFD}, {0x10000, 0xEFFFF},
  };
  for (const auto [lo, hi] : kRanges) {
    if (cp >= lo && cp <= hi) {
      return true;
    }
  }
  return false;
}

bool IsXmlNameCharNoColon(std::uint32_t cp) {
  return IsXmlNameStartCharNoColon(cp) || cp == '-' || cp == '.' || (cp >= '0' && cp <= '9') ||
         cp == 0xB7 || (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x203F && cp <= 0x2040);
}

bool IsValidNameToken(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  std::size_t pos = 0;
  std::uint32_t cp = 0;
  if (!DecodeUtf8Codepoint(name, pos, cp) || !IsXmlNameStartCharNoColon(cp)) {
    return false;
  }
  while (pos < name.size()) {
    if (!DecodeUtf8Codepoint(name, pos, cp) || !IsXmlNameCharNoColon(cp)) {
      return false;
    }
  }
  return true;
}

/// The type of \p entity, or `std::nullopt` if it is not an XML node.
std::optional<xml::XMLNodeType> XmlTypeOf(const Registry& registry, Entity entity) {
  const auto* type = registry.try_get<xml::components::XMLNodeTypeComponent>(entity);
  return type != nullptr ? std::make_optional(type->type()) : std::nullopt;
}

struct SimulatedTreeState {
  const Registry& registry;
  Entity rootEntity = entt::null;
  Entity documentElement = entt::null;  //!< See \ref TreeModelHooks::documentElement.
  std::unordered_map<Entity, Entity> parentOverrides;
  std::unordered_map<Entity, std::unordered_set<std::string>> addedAttrs;
  std::unordered_map<Entity, std::unordered_set<std::string>> removedAttrs;
  std::unordered_map<Entity, RcString> textOverrides;

  explicit SimulatedTreeState(const Registry& reg) : registry(reg) {
    if (const auto* xmlCtx = reg.ctx().find<xml::components::XMLDocumentContext>()) {
      rootEntity = xmlCtx->rootEntity;
    }
    if (const auto* context = reg.ctx().find<TreeMutationContext>()) {
      documentElement = context->modelHooks.documentElement;
    }
  }

  /// Whether \p entity is the document or its root element. The nodes below are attached.
  bool isRoot(Entity entity) const { return entity == rootEntity || entity == documentElement; }

  Entity originalParentOf(Entity entity) const {
    const auto* tree = registry.try_get<TreeComponent>(entity);
    return tree != nullptr ? tree->parent() : entt::null;
  }

  Entity parentOf(Entity entity) const {
    if (const auto it = parentOverrides.find(entity); it != parentOverrides.end()) {
      return it->second;
    }
    return originalParentOf(entity);
  }

  bool isAncestorOrSelf(Entity candidate, Entity target) const {
    for (Entity cursor = target; cursor != entt::null; cursor = parentOf(cursor)) {
      if (cursor == candidate) {
        return true;
      }
    }
    return false;
  }

  bool wasAttached(Entity entity) const {
    if (rootEntity == entt::null || entity == entt::null) {
      return false;
    }
    for (Entity cursor = entity; cursor != entt::null; cursor = originalParentOf(cursor)) {
      if (isRoot(cursor)) {
        return true;
      }
    }
    return false;
  }

  bool isAttachedAfter(Entity entity) const {
    if (rootEntity == entt::null || entity == entt::null) {
      return false;
    }
    for (Entity cursor = entity; cursor != entt::null; cursor = parentOf(cursor)) {
      if (isRoot(cursor)) {
        return true;
      }
    }
    return false;
  }

  bool isValidInRegistry(EntityHandle handle) const {
    return handle && handle.registry() == &registry && registry.valid(handle.entity());
  }
};

Expected<void, DomError> ValidateAttributeChange(SimulatedTreeState& state,
                                                 const TreeChange& change) {
  if (!state.isValidInRegistry(change.node)) {
    return MakeDomError(DomErrorType::NotFoundError, "Target node is invalid");
  }
  if (!IsValidXmlName(change.attributeName)) {
    return MakeDomError(DomErrorType::InvalidCharacterError, "Invalid attribute name");
  }
  const Entity entity = change.node.entity();
  const auto* attrs = state.registry.try_get<AttributesComponent>(entity);
  const bool origHas = attrs != nullptr && attrs->hasAttribute(change.attributeName);
  const std::string key = change.attributeName.toString();
  if (change.kind == TreeChangeKind::SetAttribute) {
    if (state.removedAttrs[entity].erase(key) == 0 && !origHas) {
      state.addedAttrs[entity].insert(key);
    }
  } else if (state.addedAttrs[entity].erase(key) == 0 && origHas) {
    state.removedAttrs[entity].insert(key);
  }
  return {};
}

Expected<void, DomError> ValidateInsertChange(SimulatedTreeState& state, const TreeChange& change) {
  if (!state.isValidInRegistry(change.node) || !state.isValidInRegistry(change.child)) {
    return MakeDomError(DomErrorType::WrongDocumentError,
                        "Inserted node or parent does not belong to this document");
  }
  if (state.rootEntity != entt::null && change.child.entity() == state.rootEntity) {
    return MakeDomError(DomErrorType::HierarchyRequestError, "Cannot insert document root");
  }
  if (auto ok = CheckInsertedNode(state.registry, change.node.entity(), change.child.entity());
      !ok) {
    return ok;
  }
  if (state.isAncestorOrSelf(change.child.entity(), change.node.entity())) {
    return MakeDomError(DomErrorType::HierarchyRequestError,
                        "Cannot insert a node into itself or its descendant");
  }
  if (change.reference) {
    if (!state.isValidInRegistry(change.reference) ||
        state.parentOf(change.reference.entity()) != change.node.entity()) {
      return MakeDomError(DomErrorType::NotFoundError,
                          "Reference node is not a child of the target parent");
    }
  }
  state.parentOverrides[change.child.entity()] = change.node.entity();
  return {};
}

Expected<void, DomError> ValidateRemoveChange(SimulatedTreeState& state, const TreeChange& change) {
  if (!state.isValidInRegistry(change.node) || !state.isValidInRegistry(change.child)) {
    return MakeDomError(DomErrorType::WrongDocumentError,
                        "Removed node or parent does not belong to this document");
  }
  if (state.parentOf(change.child.entity()) != change.node.entity()) {
    return MakeDomError(DomErrorType::NotFoundError, "Node is not a child of the target parent");
  }
  state.parentOverrides[change.child.entity()] = entt::null;
  return {};
}

Expected<void, DomError> ValidateReplaceElementChange(SimulatedTreeState& state,
                                                      const TreeChange& change) {
  if (!state.isValidInRegistry(change.node) || !state.isValidInRegistry(change.child)) {
    return MakeDomError(DomErrorType::WrongDocumentError,
                        "Element replacement does not belong to this document");
  }
  if (change.node.entity() == change.child.entity()) {
    return MakeDomError(DomErrorType::HierarchyRequestError,
                        "Cannot replace an element with itself");
  }
  const Entity parent = state.parentOf(change.node.entity());
  state.parentOverrides[change.child.entity()] = parent;
  state.parentOverrides[change.node.entity()] = entt::null;
  if (const auto* oldTree = state.registry.try_get<TreeComponent>(change.node.entity())) {
    for (Entity child = oldTree->firstChild(); child != entt::null;
         child = state.registry.get<TreeComponent>(child).nextSibling()) {
      if (state.parentOf(child) == change.node.entity()) {
        state.parentOverrides[child] = change.child.entity();
      }
    }
  }
  return {};
}

Expected<void, DomError> ValidateOneChange(SimulatedTreeState& state, const TreeChange& change) {
  switch (change.kind) {
    case TreeChangeKind::SetAttribute:
    case TreeChangeKind::RemoveAttribute: return ValidateAttributeChange(state, change);
    case TreeChangeKind::InsertNode: return ValidateInsertChange(state, change);
    case TreeChangeKind::RemoveNode: return ValidateRemoveChange(state, change);
    case TreeChangeKind::ReplaceText:
      if (!state.isValidInRegistry(change.node)) {
        return MakeDomError(DomErrorType::NotFoundError, "Text node is invalid");
      }
      state.textOverrides[change.node.entity()] = change.value;
      return {};
    case TreeChangeKind::ReplaceElementKeepingChildren:
      return ValidateReplaceElementChange(state, change);
  }
  return MakeDomError(DomErrorType::InvalidStateError, "Unknown tree change kind");
}

struct AttachedStatsDelta {
  std::int64_t nodeDelta = 0;
  std::int64_t attributeDelta = 0;
};

/// The kind of node of \p entity. An entity that is not an XML node is an element without a value,
/// or text with one. The value alone decides nothing, because the parser also gives elements the
/// value of their text.
xml::XMLNodeType NodeTypeOf(const Registry& registry, Entity entity) {
  if (const auto* type = registry.try_get<xml::components::XMLNodeTypeComponent>(entity)) {
    return type->type();
  }
  return registry.all_of<xml::components::XMLValueComponent>(entity) ? xml::XMLNodeType::Data
                                                                     : xml::XMLNodeType::Element;
}

bool IsElementEntity(const Registry& registry, Entity entity) {
  return NodeTypeOf(registry, entity) == xml::XMLNodeType::Element;
}

bool IsSignificantText(std::string_view text) {
  return text.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

/// Whether \p entity counts as a node. As in the parser, only text of white space does not.
bool IsSignificantTreeEntity(const Registry& registry, Entity entity) {
  if (NodeTypeOf(registry, entity) != xml::XMLNodeType::Data) {
    return true;
  }
  const auto* value = registry.try_get<xml::components::XMLValueComponent>(entity);
  return value != nullptr && IsSignificantText(value->value);
}

/// Call \p visit for each child of \p parent that belongs to the document.
template <typename Visitor>
void ForEachDocumentChild(const Registry& registry, Entity parent, const Visitor& visit) {
  const auto* tree = registry.try_get<TreeComponent>(parent);
  if (tree == nullptr) {
    return;
  }
  const auto* context = registry.ctx().find<TreeMutationContext>();
  const auto isOnlyForDrawing = context != nullptr ? context->modelHooks.isOnlyForDrawing : nullptr;
  for (Entity child = tree->firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (isOnlyForDrawing == nullptr || !isOnlyForDrawing(registry, child)) {
      visit(child);
    }
  }
}

/// The root element of a document made by code, or null if it is a child of the document node.
Entity SeparateDocumentElement(const Registry& registry) {
  const auto* context = registry.ctx().find<TreeMutationContext>();
  if (context == nullptr) {
    return entt::null;
  }
  const Entity element = context->modelHooks.documentElement;
  const auto* tree = registry.valid(element) ? registry.try_get<TreeComponent>(element) : nullptr;
  return tree != nullptr && tree->parent() == entt::null ? element : Entity(entt::null);
}

void InitializeAttachedCounts(const Registry& registry,
                              xml::components::XMLDocumentContext& xmlCtx) {
  std::uint64_t nodes = 0;
  std::uint64_t attrs = 0;
  std::vector<Entity> stack{xmlCtx.rootEntity};
  if (const Entity documentElement = SeparateDocumentElement(registry);
      documentElement != entt::null) {
    stack.push_back(documentElement);
  }
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (cur != xmlCtx.rootEntity && IsSignificantTreeEntity(registry, cur)) {
      ++nodes;
    }
    if (const auto* attrComp = registry.try_get<AttributesComponent>(cur)) {
      attrs += attrComp->attributeCount();
    }
    ForEachDocumentChild(registry, cur, [&stack](Entity child) { stack.push_back(child); });
  }
  xmlCtx.attachedSignificantNodes = nodes;
  xmlCtx.attachedTotalAttributes = attrs;
  xmlCtx.attachedCountsValid = true;
}

int SimulatedElementDepth(const Registry& registry, const SimulatedTreeState& state,
                          Entity entity) {
  if (entity == entt::null || entity == state.rootEntity) {
    return 0;
  }
  int depth = IsElementEntity(registry, entity) ? 1 : 0;
  for (Entity cur = state.parentOf(entity); cur != entt::null && cur != state.rootEntity;
       cur = state.parentOf(cur)) {
    ++depth;
  }
  return depth;
}

void AccumulateDetachedSubtreeDelta(const Registry& registry, const SimulatedTreeState& state,
                                    Entity root, std::unordered_set<Entity>& counted,
                                    AttachedStatsDelta& delta) {
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (cur == entt::null || !counted.insert(cur).second) {
      continue;
    }
    if (cur != state.rootEntity && IsSignificantTreeEntity(registry, cur)) {
      --delta.nodeDelta;
    }
    if (const auto* attrComp = registry.try_get<AttributesComponent>(cur)) {
      delta.attributeDelta -= static_cast<std::int64_t>(attrComp->attributeCount());
    }
    ForEachDocumentChild(registry, cur, [&](Entity child) {
      if (state.parentOf(child) == cur) {
        stack.push_back(child);
      }
    });
  }
}

/// How many attributes of an element a group of changes adds and removes.
struct AttributeDelta {
  std::size_t added = 0;
  std::size_t removed = 0;
};

AttributeDelta AttributeDeltaOf(const SimulatedTreeState& state, Entity entity) {
  const auto added = state.addedAttrs.find(entity);
  const auto removed = state.removedAttrs.find(entity);
  return {.added = added != state.addedAttrs.end() ? added->second.size() : 0,
          .removed = removed != state.removedAttrs.end() ? removed->second.size() : 0};
}

/// Check that \p entity has at most as many attributes after the changes as the parser accepts.
Expected<void, TreeChangeError> CheckAttributesOfElement(
    const Registry& registry, const SimulatedTreeState& state,
    const xml::components::XMLDocumentContext& xmlCtx, Entity entity) {
  const auto* attributes = registry.try_get<AttributesComponent>(entity);
  const AttributeDelta changes = AttributeDeltaOf(state, entity);
  const std::uint64_t count =
      (attributes != nullptr ? attributes->attributeCount() : 0) + changes.added - changes.removed;
  if (count > xmlCtx.maximumSourceEditAttributesPerElement) {
    return MakeLimitError(DiagnosticKind::AttributeLimit,
                          "Element exceeds maximum attributes-per-element limit");
  }
  return {};
}

/// Add the nodes and attributes of the inserted tree \p root to \p delta, and check the number of
/// attributes of each element in it. \p counted has the nodes that this group already added.
Expected<void, TreeChangeError> AccumulateAttachedSubtreeDelta(
    const Registry& registry, const SimulatedTreeState& state,
    const xml::components::XMLDocumentContext& xmlCtx, Entity root,
    std::unordered_set<Entity>& counted, AttachedStatsDelta& delta) {
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (cur == entt::null || !counted.insert(cur).second) {
      continue;
    }
    if (cur != state.rootEntity && IsSignificantTreeEntity(registry, cur)) {
      ++delta.nodeDelta;
    }
    if (const auto* attrComp = registry.try_get<AttributesComponent>(cur)) {
      delta.attributeDelta += static_cast<std::int64_t>(attrComp->attributeCount());
      if (auto ok = CheckAttributesOfElement(registry, state, xmlCtx, cur); !ok) {
        return ok;
      }
    }
    ForEachDocumentChild(registry, cur, [&](Entity child) {
      if (state.parentOf(child) == cur) {
        stack.push_back(child);
      }
    });
  }
  return {};
}

int MaxSubtreeElementDepth(const Registry& registry, const SimulatedTreeState& state, Entity root,
                           int rootDepth) {
  int maxDepth = IsElementEntity(registry, root) ? rootDepth : 0;
  std::vector<std::pair<Entity, int>> stack{{root, rootDepth}};
  while (!stack.empty()) {
    const Entity cur = stack.back().first;
    const int depth = stack.back().second;
    stack.pop_back();
    ForEachDocumentChild(registry, cur, [&](Entity child) {
      if (state.parentOf(child) != cur) {
        return;
      }
      const int childDepth = IsElementEntity(registry, child) ? depth + 1 : depth;
      maxDepth = std::max(maxDepth, childDepth);
      stack.emplace_back(child, childDepth);
    });
  }
  return maxDepth;
}

Expected<void, TreeChangeError> CheckAttributeDeltas(
    const Registry& registry, const SimulatedTreeState& state,
    const xml::components::XMLDocumentContext& xmlCtx, AttachedStatsDelta& delta) {
  std::unordered_set<Entity> touched;
  for (const auto& [entity, _] : state.addedAttrs) {
    touched.insert(entity);
  }
  for (const auto& [entity, _] : state.removedAttrs) {
    touched.insert(entity);
  }
  for (const Entity entity : touched) {
    if (!state.isAttachedAfter(entity)) {
      continue;
    }
    if (auto ok = CheckAttributesOfElement(registry, state, xmlCtx, entity); !ok) {
      return ok;
    }
    const AttributeDelta changes = AttributeDeltaOf(state, entity);
    delta.attributeDelta +=
        static_cast<std::int64_t>(changes.added) - static_cast<std::int64_t>(changes.removed);
  }
  return {};
}

void AccumulateTextSignificanceDeltas(const Registry& registry, const SimulatedTreeState& state,
                                      AttachedStatsDelta& delta) {
  for (const auto& [entity, newValue] : state.textOverrides) {
    if (!state.isAttachedAfter(entity) || NodeTypeOf(registry, entity) != xml::XMLNodeType::Data) {
      continue;
    }
    const bool wasSig = IsSignificantTreeEntity(registry, entity);
    const bool nowSig = IsSignificantText(newValue);
    if (!wasSig && nowSig) {
      ++delta.nodeDelta;
    } else if (wasSig && !nowSig) {
      --delta.nodeDelta;
    }
  }
}

Expected<void, TreeChangeError> AccumulateStructureDeltas(
    const Registry& registry, const SimulatedTreeState& state,
    const xml::components::XMLDocumentContext& xmlCtx, AttachedStatsDelta& delta) {
  std::unordered_set<Entity> countedDetached;
  std::unordered_set<Entity> countedAttached;
  for (const auto& [entity, newParent] : state.parentOverrides) {
    const bool before = state.wasAttached(entity);
    const bool after = state.isAttachedAfter(entity);
    if (before && !after) {
      AccumulateDetachedSubtreeDelta(registry, state, entity, countedDetached, delta);
    } else if (!before && after) {
      if (auto ok = AccumulateAttachedSubtreeDelta(registry, state, xmlCtx, entity, countedAttached,
                                                   delta);
          !ok) {
        return ok;
      }
    }
    if (after && newParent != entt::null) {
      const int rootDepth = SimulatedElementDepth(registry, state, entity);
      if (MaxSubtreeElementDepth(registry, state, entity, rootDepth) >
          xmlCtx.maximumSourceEditTreeDepth) {
        return MakeLimitError(DiagnosticKind::DepthLimit, "Tree exceeds maximum depth limit");
      }
    }
  }
  return {};
}

Expected<AttachedStatsDelta, TreeChangeError> CheckAttachedLimits(Registry& registry,
                                                                  const SimulatedTreeState& state) {
  auto* xmlCtx = registry.ctx().find<xml::components::XMLDocumentContext>();
  if (xmlCtx == nullptr || state.rootEntity == entt::null) {
    return AttachedStatsDelta{};
  }
  if (!xmlCtx->attachedCountsValid) {
    InitializeAttachedCounts(registry, *xmlCtx);
  }
  AttachedStatsDelta delta;
  if (auto ok = AccumulateStructureDeltas(registry, state, *xmlCtx, delta); !ok) {
    return Unexpected(ok.error());
  }
  if (auto ok = CheckAttributeDeltas(registry, state, *xmlCtx, delta); !ok) {
    return Unexpected(ok.error());
  }
  AccumulateTextSignificanceDeltas(registry, state, delta);
  const std::int64_t finalNodes =
      static_cast<std::int64_t>(xmlCtx->attachedSignificantNodes) + delta.nodeDelta;
  // INVARIANT: Nodes that were added without an observer are not refused, so there can be more than
  // the limit. A change that adds none is still possible then.
  if (delta.nodeDelta > 0 &&
      finalNodes > static_cast<std::int64_t>(xmlCtx->maximumSourceEditTreeNodes)) {
    return MakeLimitError(DiagnosticKind::NodeLimit, "Tree exceeds maximum node limit");
  }
  const std::int64_t finalAttrs =
      static_cast<std::int64_t>(xmlCtx->attachedTotalAttributes) + delta.attributeDelta;
  if (delta.attributeDelta > 0 &&
      finalAttrs > static_cast<std::int64_t>(xmlCtx->maximumSourceEditTotalAttributes)) {
    return MakeLimitError(DiagnosticKind::AttributeLimit, "Tree exceeds maximum attribute limit");
  }
  return delta;
}

Expected<AttachedStatsDelta, TreeChangeError> ValidateGroup(Registry& registry,
                                                            const std::vector<TreeChange>& group) {
  SimulatedTreeState state(registry);
  for (const TreeChange& change : group) {
    if (auto ok = ValidateOneChange(state, change); !ok) {
      return Unexpected(TreeChangeError{.error = ok.error()});
    }
  }
  return CheckAttachedLimits(registry, state);
}

void ApplyReplaceElementDefault(Registry& registry, EntityHandle oldElement,
                                EntityHandle newElement) {
  auto& oldTree = oldElement.get<TreeComponent>();
  const Entity parent = oldTree.parent();
  const Entity next = oldTree.nextSibling();
  std::vector<Entity> children;
  for (Entity child = oldTree.firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    children.push_back(child);
  }
  for (const Entity child : children) {
    newElement.get<TreeComponent>().appendChild(registry, child);
  }
  if (parent != entt::null) {
    registry.get<TreeComponent>(parent).insertBefore(registry, newElement.entity(), next);
    registry.get<TreeComponent>(parent).removeChild(registry, oldElement.entity());
  }
}

bool IsTextEntity(const Registry& registry, Entity entity) {
  const xml::XMLNodeType type = NodeTypeOf(registry, entity);
  return type == xml::XMLNodeType::Data || type == xml::XMLNodeType::CData;
}

/// The node whose contents change with \p node: the parent of a text, or else \p node.
EntityHandle ContentsOwner(EntityHandle node) {
  Registry& registry = *node.registry();
  if (!node.valid() || !IsTextEntity(registry, node.entity())) {
    return node;
  }
  const Entity parent = node.get<TreeComponent>().parent();
  return parent == entt::null ? EntityHandle() : EntityHandle(registry, parent);
}

/// Update the contents of the nodes whose text or children were changed by \p group, each one once.
void ApplyContentsAfterChanges(const TreeModelHooks& hooks, const std::vector<TreeChange>& group) {
  if (!hooks.applyContents) {
    return;
  }
  // INVARIANT: Read the contents of a node only once, after the last change. A read goes through
  // all children, so a read for each removed child would take quadratic time.
  std::unordered_set<Entity> updated;
  for (const TreeChange& change : group) {
    if (change.kind != TreeChangeKind::InsertNode && change.kind != TreeChangeKind::RemoveNode &&
        change.kind != TreeChangeKind::ReplaceText) {
      continue;
    }
    for (const EntityHandle node : {change.node, change.child}) {
      const EntityHandle owner = node ? ContentsOwner(node) : EntityHandle();
      if (owner.valid() && updated.insert(owner.entity()).second) {
        hooks.applyContents(owner);
      }
    }
  }
}

/// For each parent that a group removes texts from, a text that it had after the last one.
using KnownTexts = std::unordered_map<Entity, Entity>;

/// The first text from \p begin to the sibling \p end, or `entt::null`.
Entity FindText(Registry& registry, Entity begin, Entity end) {
  auto& mutations = registry.ctx().get<TreeMutationContext>();
  for (Entity node = begin; node != end && node != entt::null;
       node = registry.get<TreeComponent>(node).nextSibling()) {
    ++mutations.textSiblingsRead;
    if (IsTextEntity(registry, node)) {
      return node;
    }
  }
  return entt::null;
}

/// Whether \p parent has a text other than its child \p node. Updates \p knownTexts.
bool HasOtherText(Registry& registry, Entity parent, Entity node, KnownTexts& knownTexts) {
  Entity& text = knownTexts.try_emplace(parent, entt::null).first->second;
  if (text != entt::null && text != node && registry.valid(text) &&
      registry.get<TreeComponent>(text).parent() == parent) {
    return true;
  }
  text = FindText(registry, registry.get<TreeComponent>(node).nextSibling(), entt::null);
  if (text == entt::null) {
    text = FindText(registry, registry.get<TreeComponent>(parent).firstChild(), node);
  }
  return text != entt::null;
}

/// Empty the value of the parent of \p node if \p node is the last text in it and is about to
/// leave. The value is a copy of the text, and a reader would take it for text that is still there.
///
/// @param node Node that is about to be removed or moved.
/// @param newParent Parent that \p node moves to, or null if it is removed.
/// @param knownTexts Texts from the earlier changes of the group, to not read all siblings again.
void EmptyValueOfParentLeftByText(Registry& registry, Entity node, Entity newParent,
                                  KnownTexts& knownTexts) {
  const Entity parent = registry.get<TreeComponent>(node).parent();
  if (parent == entt::null || parent == newParent || !IsTextEntity(registry, node)) {
    return;
  }
  auto* value = registry.try_get<xml::components::XMLValueComponent>(parent);
  if (value == nullptr || value->value.empty()) {
    return;
  }
  if (!HasOtherText(registry, parent, node, knownTexts)) {
    value->value = RcString();
  }
}

void ApplyNodeStructureChange(Registry& registry, const TreeModelHooks& hooks,
                              const TreeChange& change, KnownTexts& knownTexts) {
  if (change.kind != TreeChangeKind::ReplaceElementKeepingChildren) {
    EmptyValueOfParentLeftByText(
        registry, change.child.entity(),
        change.kind == TreeChangeKind::InsertNode ? change.node.entity() : Entity(entt::null),
        knownTexts);
  }
  if (change.kind == TreeChangeKind::InsertNode) {
    if (hooks.onInsert) {
      hooks.onInsert(change.node, change.child, change.reference);
    } else {
      TreeMutationContext::DefaultInsertBefore(change.node, change.child, change.reference);
    }
    return;
  }
  if (change.kind == TreeChangeKind::RemoveNode) {
    if (hooks.onRemove) {
      hooks.onRemove(change.node, change.child);
    } else {
      TreeMutationContext::DefaultRemoveChild(change.node, change.child);
    }
    return;
  }
  if (hooks.onReplaceElement) {
    hooks.onReplaceElement(change.node, change.child);
  } else {
    ApplyReplaceElementDefault(registry, change.node, change.child);
  }
}

void ApplyAttributeChange(Registry& registry, const TreeModelHooks& hooks,
                          const TreeChange& change) {
  auto& attributes = change.node.get_or_emplace<AttributesComponent>();
  const bool removed = change.kind == TreeChangeKind::RemoveAttribute;
  if (removed) {
    attributes.removeAttribute(registry, change.attributeName);
  } else {
    attributes.setAttribute(registry, change.attributeName, change.value);
  }
  if (hooks.applyAttribute && !change.skipModelHook) {
    hooks.applyAttribute(change.node, change.attributeName, removed,
                         removed || change.markSettledTransformPaint);
  }
}

void ApplyOneChange(Registry& registry, const TreeModelHooks& hooks, const TreeChange& change,
                    KnownTexts& knownTexts) {
  switch (change.kind) {
    case TreeChangeKind::SetAttribute:
    case TreeChangeKind::RemoveAttribute: ApplyAttributeChange(registry, hooks, change); return;
    case TreeChangeKind::ReplaceText:
      TreeMutationContext::DefaultSetValue(change.node, change.value);
      return;
    case TreeChangeKind::InsertNode:
    case TreeChangeKind::RemoveNode:
    case TreeChangeKind::ReplaceElementKeepingChildren:
      ApplyNodeStructureChange(registry, hooks, change, knownTexts);
      return;
  }
}

Entity CurrentSimulatedParent(const Registry& registry,
                              const std::unordered_map<Entity, Entity>& overrides, Entity entity) {
  if (const auto it = overrides.find(entity); it != overrides.end()) {
    return it->second;
  }
  if (!registry.valid(entity)) {
    return entt::null;
  }
  const auto* tree = registry.try_get<TreeComponent>(entity);
  return tree != nullptr ? tree->parent() : entt::null;
}

/// The next sibling of \p entity that belongs to the document, if \p entity is in the source. The
/// nodes that a document model adds, for example to draw it, have no range and no XML type. In a
/// tree without source, such as a removed or new element, it is the next sibling.
Entity NextObservedSiblingInTree(Registry& registry, const TreeObserver* observer, Entity entity) {
  const bool hasSource =
      observer != nullptr && observer->nodeRange(EntityHandle(registry, entity)).has_value();
  for (Entity cur = registry.get<TreeComponent>(entity).nextSibling(); cur != entt::null;
       cur = registry.get<TreeComponent>(cur).nextSibling()) {
    if (!hasSource || registry.all_of<xml::components::XMLNodeTypeComponent>(cur) ||
        observer->nodeRange(EntityHandle(registry, cur)).has_value()) {
      return cur;
    }
  }
  return entt::null;
}

bool IsNoOpSamePositionMove(Registry& registry, const TreeObserver* observer, Entity oldParent,
                            const std::unordered_map<Entity, Entity>& parentOverrides,
                            const TreeChange& change) {
  if (oldParent != change.node.entity()) {
    return false;
  }
  if (change.reference == change.child) {
    return true;
  }
  if (!parentOverrides.empty()) {
    return false;
  }
  const Entity nextXml = NextObservedSiblingInTree(registry, observer, change.child.entity());
  return (!change.reference.valid() && nextXml == entt::null) ||
         (change.reference.valid() && nextXml == change.reference.entity());
}

void AppendNormalizedChange(Registry& registry, const TreeObserver* observer,
                            std::unordered_map<Entity, Entity>& parentOverrides,
                            std::vector<TreeChange>& normalized, TreeChange& change) {
  if (change.kind == TreeChangeKind::RemoveNode && change.child.valid()) {
    parentOverrides[change.child.entity()] = entt::null;
  } else if (change.kind == TreeChangeKind::ReplaceElementKeepingChildren && change.node.valid() &&
             change.child.valid()) {
    parentOverrides[change.child.entity()] =
        CurrentSimulatedParent(registry, parentOverrides, change.node.entity());
    parentOverrides[change.node.entity()] = entt::null;
  } else if (change.kind == TreeChangeKind::InsertNode && change.child.valid()) {
    const Entity oldParent =
        CurrentSimulatedParent(registry, parentOverrides, change.child.entity());
    if (oldParent != entt::null) {
      if (IsNoOpSamePositionMove(registry, observer, oldParent, parentOverrides, change)) {
        return;
      }
      normalized.push_back(TreeChange::RemoveNode(EntityHandle(registry, oldParent), change.child));
    }
    parentOverrides[change.child.entity()] = change.node.entity();
  }
  normalized.push_back(std::move(change));
}

void NormalizeMoveChanges(Registry& registry, const TreeObserver* observer,
                          std::vector<TreeChange>& group) {
  std::unordered_map<Entity, Entity> parentOverrides;
  std::vector<TreeChange> normalized;
  normalized.reserve(group.size());
  for (TreeChange& change : group) {
    AppendNormalizedChange(registry, observer, parentOverrides, normalized, change);
  }
  group = std::move(normalized);
}

/// The nodes that \p group inserts.
std::unordered_set<Entity> InsertedNodes(const std::vector<TreeChange>& group) {
  std::unordered_set<Entity> nodes;
  for (const TreeChange& change : group) {
    if (change.kind == TreeChangeKind::InsertNode && change.child.valid()) {
      nodes.insert(change.child.entity());
    }
  }
  return nodes;
}

/// Let \p observer check \p group and add changes to it. If the group is refused, destroy the nodes
/// that the observer made for it.
Expected<AttachedStatsDelta, TreeChangeError> CheckObserverAndRevalidate(
    Registry& registry, TreeObserver* observer, std::vector<TreeChange>& group,
    AttachedStatsDelta initialDelta) {
  if (observer == nullptr) {
    return initialDelta;
  }
  const std::size_t originalSize = group.size();
  const std::unordered_set<Entity> originalNodes = InsertedNodes(group);
  Expected<AttachedStatsDelta, TreeChangeError> result = initialDelta;
  if (auto ok = observer->check(group); !ok) {
    result = Unexpected(TreeChangeError{.error = ok.error()});
  } else if (!group.empty() && group.size() != originalSize) {
    result = ValidateGroup(registry, group);
  }
  if (!result) {
    for (const Entity node : InsertedNodes(group)) {
      if (!originalNodes.contains(node)) {
        registry.destroy(node);
      }
    }
  }
  return result;
}

void ApplyAttachedCountDelta(Registry& registry, const AttachedStatsDelta& delta) {
  auto* xmlCtx = registry.ctx().find<xml::components::XMLDocumentContext>();
  if (xmlCtx == nullptr || !xmlCtx->attachedCountsValid) {
    return;
  }
  const std::int64_t nextNodes =
      static_cast<std::int64_t>(xmlCtx->attachedSignificantNodes) + delta.nodeDelta;
  const std::int64_t nextAttrs =
      static_cast<std::int64_t>(xmlCtx->attachedTotalAttributes) + delta.attributeDelta;
  xmlCtx->attachedSignificantNodes = nextNodes > 0 ? static_cast<std::uint64_t>(nextNodes) : 0;
  xmlCtx->attachedTotalAttributes = nextAttrs > 0 ? static_cast<std::uint64_t>(nextAttrs) : 0;
}

void ApplyChanges(Registry& registry, const TreeModelHooks& hooks,
                  const std::vector<TreeChange>& group) {
  std::shared_ptr<void> deferral =
      group.size() > 1 && hooks.deferContents ? hooks.deferContents() : nullptr;
  registry.ctx().get<TreeMutationContext>().parentWithCurrentText = entt::null;
  KnownTexts knownTexts;
  for (const TreeChange& change : group) {
    ApplyOneChange(registry, hooks, change, knownTexts);
  }
  deferral.reset();
  ApplyContentsAfterChanges(hooks, group);
  if (hooks.afterChanges) {
    hooks.afterChanges(group);
  }
}

/// Tell the observer and the document model that \p group is applied, and free the removed nodes.
void FinishChanges(TreeMutationContext& ctx, std::shared_ptr<TreeObserver> observer,
                   const std::vector<TreeChange>& group, std::shared_ptr<void> writeBatch) {
  if (observer != nullptr) {
    observer->commit();
  }
  if (ctx.modelHooks.bumpRevision && group.front().node.valid()) {
    ctx.modelHooks.bumpRevision(group.front().node);
  }
  if (observer == nullptr || observer->usesRemovedNodes()) {
    return;
  }
  // INVARIANT: The write batch keeps the removed nodes, so it ends before they are freed. The
  // document can end with it, so nothing here uses the document afterwards but the callback, which
  // finds out whether it still exists.
  const std::function<void()> freeRemovedNodes = ctx.freeRemovedNodes;
  observer.reset();
  writeBatch.reset();
  freeRemovedNodes();
}

}  // namespace

bool IsValidXmlName(const xml::XMLQualifiedNameRef& name) {
  const std::string_view localName = name.name;
  if (!name.namespacePrefix.empty()) {
    return IsValidNameToken(name.namespacePrefix) && IsValidNameToken(localName);
  }
  const std::size_t colon = localName.find(':');
  if (colon == std::string_view::npos) {
    return IsValidNameToken(localName);
  }
  return IsValidNameToken(localName.substr(0, colon)) &&
         IsValidNameToken(localName.substr(colon + 1));
}

Expected<void, DomError> CheckInsertedNode(const Registry& registry, Entity parent, Entity child) {
  const std::optional<xml::XMLNodeType> parentType = XmlTypeOf(registry, parent);
  if (parentType && parentType != xml::XMLNodeType::Element &&
      parentType != xml::XMLNodeType::Document) {
    return MakeDomError(DomErrorType::HierarchyRequestError,
                        "Only an element or the document can have children");
  }
  const std::optional<xml::XMLNodeType> childType = XmlTypeOf(registry, child);
  if (childType == xml::XMLNodeType::Document) {
    return MakeDomError(DomErrorType::HierarchyRequestError, "Cannot insert a document");
  }
  if (childType == xml::XMLNodeType::Element &&
      !IsValidXmlName(registry.get<TreeComponent>(child).tagName())) {
    return MakeDomError(DomErrorType::InvalidCharacterError, "Invalid element name");
  }
  return {};
}

Expected<void, DomError> ExecuteTreeChanges(Registry& registry, std::vector<TreeChange>& group) {
  if (const Expected<void, TreeChangeError> result = TryTreeChanges(registry, group); !result) {
    return Unexpected(result.error().error);
  }
  return {};
}

Expected<void, TreeChangeError> TryTreeChanges(Registry& registry, std::vector<TreeChange>& group) {
  if (group.empty()) {
    return {};
  }
  // INVARIANT: The context is found without write access of this function, because it has the hook
  // that gets the access. It exists from the creation of the document to its end, the hook never
  // changes, and the end of a view touches neither. The functions of SVGElement, SVGDocument and
  // SourceView have write access already. XMLNode has no locks, so its callers need access or a
  // document that no other thread uses, for reading a node as well as for changing one.
  auto& ctx = registry.ctx().get<TreeMutationContext>();
  std::shared_ptr<void> writeBatch =
      ctx.modelHooks.acquireWriteBatch ? ctx.modelHooks.acquireWriteBatch() : nullptr;

  // INVARIANT: The observer is released before the write access ends. It can own a handle of the
  // document, which the write batch keeps alive.
  std::shared_ptr<TreeObserver> observer = ctx.currentObserver();
  NormalizeMoveChanges(registry, observer.get(), group);
  if (group.empty()) {
    return {};
  }
  Expected<AttachedStatsDelta, TreeChangeError> delta = ValidateGroup(registry, group);
  if (!delta) {
    return Unexpected(delta.error());
  }
  delta = CheckObserverAndRevalidate(registry, observer.get(), group, *delta);
  if (!delta) {
    return Unexpected(delta.error());
  }
  if (group.empty()) {
    return {};
  }
  ApplyChanges(registry, ctx.modelHooks, group);
  ApplyAttachedCountDelta(registry, *delta);
  FinishChanges(ctx, std::move(observer), group, std::move(writeBatch));
  return {};
}

}  // namespace donner::components
