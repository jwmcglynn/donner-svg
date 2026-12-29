#include "donner/svg/components/TreeMutation.h"

#include <algorithm>
#include <optional>
#include <string_view>

#include "donner/base/Utils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/svg/components/CurrentView.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/MatchedPropertiesCache.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"

namespace donner::svg::components {
namespace {

void CheckValid(EntityHandle handle, const char* name) {
  UTILS_RELEASE_ASSERT_MSG(handle, name);
  UTILS_RELEASE_ASSERT_MSG(handle.valid(), name);
  UTILS_RELEASE_ASSERT_MSG(handle.all_of<donner::components::TreeComponent>(), name);
}

void CheckSameRegistry(EntityHandle lhs, EntityHandle rhs) {
  UTILS_RELEASE_ASSERT_MSG(lhs.registry() == rhs.registry(),
                           "TreeMutation entities must belong to the same Registry");
}

Entity ParentOf(EntityHandle handle) {
  return handle.get<donner::components::TreeComponent>().parent();
}

bool IsAncestorOf(EntityHandle ancestor, EntityHandle node) {
  Registry& registry = *ancestor.registry();
  for (Entity cursor = ParentOf(node); cursor != entt::null;
       cursor = registry.get<donner::components::TreeComponent>(cursor).parent()) {
    if (cursor == ancestor.entity()) {
      return true;
    }
  }

  return false;
}

void CheckCanInsert(EntityHandle parent, EntityHandle newNode) {
  CheckValid(parent, "parent is invalid");
  CheckValid(newNode, "newNode is invalid");
  CheckSameRegistry(parent, newNode);
  UTILS_RELEASE_ASSERT_MSG(parent.entity() != newNode.entity(),
                           "Cannot insert an entity as a child of itself");
  if (newNode.get<donner::components::TreeComponent>().firstChild() != entt::null) {
    UTILS_RELEASE_ASSERT_MSG(!IsAncestorOf(newNode, parent),
                             "Cannot insert an ancestor as a child of its descendant");
  }
}

components::RenderTreeState& GetRenderTreeState(EntityHandle handle) {
  auto& registry = *handle.registry();
  if (!registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().emplace<components::RenderTreeState>();
  }
  return registry.ctx().get<components::RenderTreeState>();
}

void MarkNeedsFullRebuild(EntityHandle handle) {
  MatchedPropertiesCache::discardComputedStyles(*handle.registry());
  handle.registry()->clear<components::ComputedAbsoluteTransformComponent>();
  auto& renderState = GetRenderTreeState(handle);
  renderState.needsFullRebuild = true;
  renderState.requestFullStyleRecompute();
}

void MarkDirty(EntityHandle handle, uint16_t flags) {
  if ((flags & (components::DirtyFlagsComponent::Transform |
                components::DirtyFlagsComponent::WorldTransform)) != 0) {
    handle.remove<components::ComputedAbsoluteTransformComponent>();
  }
  handle.get_or_emplace<components::DirtyFlagsComponent>().mark(flags);
}

void BumpMutationRevision(EntityHandle handle) {
  if (auto* context = handle.registry()->ctx().find<components::SVGDocumentContext>()) {
    context->bumpMutationRevision();
  }
}

std::optional<DocumentWriteAccess> AcquireWriteAccess(EntityHandle handle) {
  auto* context = handle.registry()->ctx().find<components::SVGDocumentContext>();
  if (context == nullptr) {
    return std::nullopt;
  }

  return context->writeAccess();
}

template <typename Func>
void ForSubtreeInclusive(EntityHandle root, const Func& func) {
  donner::components::ForAllChildrenRecursive(root, func);
}

void MarkDirtySubtree(EntityHandle root, uint16_t flags) {
  ForSubtreeInclusive(root, [flags](EntityHandle node) {
    if (node.any_of<ElementTypeComponent, ShadowEntityComponent>()) {
      MarkDirty(node, flags);
    }
  });
}

DetachedNodeState* FindDetachedNodeState(Registry& registry) {
  auto* context = registry.ctx().find<components::SVGDocumentContext>();
  return context != nullptr ? &context->detachedNodeState() : nullptr;
}

/// Resolve the document's current view again if an element in \p root has its ID, after the subtree
/// was attached or detached.
void UpdateCurrentViewInSubtree(EntityHandle root) {
  Registry& registry = *root.registry();
  const auto* context = registry.ctx().find<const SVGDocumentContext>();
  if (context == nullptr || context->currentViewId.empty()) {
    return;
  }
  bool found = false;
  ForSubtreeInclusive(root, [&](EntityHandle node) {
    const auto* id = node.try_get<IdComponent>();
    found = found || (id != nullptr && id->id() == context->currentViewId);
  });
  if (found) {
    UpdateCurrentView(registry, context->currentViewId);
  }
}

void MarkAttachedSubtree(EntityHandle root) {
  DetachedNodeState* detachedNodeState = FindDetachedNodeState(*root.registry());
  ForSubtreeInclusive(root, [detachedNodeState](EntityHandle node) {
    auto& lifetime = node.get_or_emplace<components::NodeLifetimeComponent>();
    if (detachedNodeState != nullptr && !lifetime.isAttached()) {
      const Entity detachedRoot =
          lifetime.detachedRoot != entt::null ? lifetime.detachedRoot : node.entity();
      if (detachedRoot == node.entity()) {
        detachedNodeState->removeDetachedRoot(detachedRoot);
        node.remove<CreatedRootComponent>();
      }
    }
    lifetime.markAttached();
  });
  UpdateCurrentViewInSubtree(root);
}

void MarkDetachedSubtree(EntityHandle root, Entity detachedRoot) {
  DetachedNodeState* detachedNodeState = FindDetachedNodeState(*root.registry());
  auto* budget = root.registry()->ctx().find<ParsedPayloadResourceBudget>();
  ForSubtreeInclusive(root, [detachedNodeState, detachedRoot, budget](EntityHandle node) {
    if (budget != nullptr) {
      // INVARIANT: The attributes count while the element is in the document. An insertion reserves
      // them again.
      (void)budget->reserve(node.entity(), 0, ParsedPayloadResourceBudget::Category::Attribute);
    }
    auto& lifetime = node.get_or_emplace<components::NodeLifetimeComponent>();
    if (detachedNodeState != nullptr && !lifetime.isAttached()) {
      const Entity oldDetachedRoot =
          lifetime.detachedRoot != entt::null ? lifetime.detachedRoot : node.entity();
      if (oldDetachedRoot != detachedRoot && oldDetachedRoot == node.entity()) {
        detachedNodeState->removeDetachedRoot(oldDetachedRoot);
        node.remove<CreatedRootComponent>();
      }
    }
    lifetime.markDetached(detachedRoot);
  });
  UpdateCurrentViewInSubtree(root);
}

void MarkDetachedSubtree(EntityHandle root) {
  MarkDetachedSubtree(root, root.entity());
  components::NodeLifetimeCollector::EnqueueDetachedRoot(*root.registry(), root.entity());
}

void AdoptParentLifetime(EntityHandle parent, EntityHandle child) {
  const auto* parentLifetime = parent.try_get<components::NodeLifetimeComponent>();
  if (parentLifetime == nullptr || parentLifetime->isAttached()) {
    MarkAttachedSubtree(child);
    return;
  }

  const Entity detachedRoot =
      parentLifetime->detachedRoot != entt::null ? parentLifetime->detachedRoot : parent.entity();
  MarkDetachedSubtree(child, detachedRoot);
}

void MarkOldParentDirty(EntityHandle node) {
  const Entity oldParent = ParentOf(node);
  if (oldParent == entt::null) {
    return;
  }

  EntityHandle oldParentHandle(*node.registry(), oldParent);
  MarkNeedsFullRebuild(oldParentHandle);
  MarkDirty(oldParentHandle, components::DirtyFlagsComponent::All);
}

std::optional<EntityHandle> TextValueParent(EntityHandle node) {
  const auto xmlNode = xml::XMLNode::TryCast(node);
  if (!xmlNode || (xmlNode->type() != xml::XMLNode::Type::Data &&
                   xmlNode->type() != xml::XMLNode::Type::CData)) {
    return std::nullopt;
  }
  const Entity parent = ParentOf(node);
  if (parent == entt::null || !node.registry()->all_of<ElementTypeComponent>(parent)) {
    return std::nullopt;
  }
  return EntityHandle(*node.registry(), parent);
}

bool HasNonWhitespaceValue(EntityHandle node) {
  const auto* value = node.try_get<donner::xml::components::XMLValueComponent>();
  return value &&
         std::string_view(value->value.data(), value->value.size()).find_first_not_of(" \t\r\n") !=
             std::string_view::npos;
}

bool IsTextDataNode(EntityHandle node) {
  const auto xmlNode = xml::XMLNode::TryCast(node);
  return xmlNode && (xmlNode->type() == xml::XMLNode::Type::Data ||
                     xmlNode->type() == xml::XMLNode::Type::CData);
}

struct DirectTextStats {
  std::size_t bytes = 0;
  std::size_t chunks = 0;
};

DirectTextStats MeasureDirectText(const xml::XMLNode& parentNode) {
  DirectTextStats stats;
  auto& mutations =
      parentNode.entityHandle().registry()->ctx().get<donner::components::TreeMutationContext>();
  for (std::optional<xml::XMLNode> child = parentNode.firstChild(); child;
       child = child->nextSibling()) {
    ++mutations.textSiblingsRead;
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      ++stats.chunks;
      if (const std::optional<RcString> value = child->value()) {
        stats.bytes += value->size();
      }
    }
  }
  return stats;
}

std::string CollectDirectText(const xml::XMLNode& parentNode, std::size_t reserveBytes) {
  std::string result;
  result.reserve(reserveBytes);
  for (std::optional<xml::XMLNode> child = parentNode.firstChild(); child;
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      if (const std::optional<RcString> value = child->value()) {
        result.append(value->data(), value->size());
      }
    }
  }
  return result;
}

void InvalidateTextLayoutIfPresent(EntityHandle handle) {
  if (const auto* context = handle.registry()->ctx().find<components::SVGDocumentContext>();
      context != nullptr && context->invalidateTextLayout != nullptr) {
    context->invalidateTextLayout(handle);
  }
}

bool TryReserveProjectedBytes(EntityHandle handle, const DirectTextStats& stats,
                              ParsedPayloadResourceBudget::Category category) {
  auto* budget = handle.registry()->ctx().find<ParsedPayloadResourceBudget>();
  if (budget == nullptr) {
    return true;
  }
  const std::optional<std::size_t> estimated =
      ParsedPayloadResourceBudget::estimateProjectedContentBytes(stats.bytes, stats.chunks);
  if (!estimated.has_value()) {
    budget->recordRejection();
    return false;
  }
  return budget->reserve(handle.entity(), *estimated, category);
}

void ResetOverLimitTextInTree(EntityHandle parent, const xml::XMLNode& parentNode) {
  auto& text = parent.get<components::TextComponent>();
  text.text = RcString();
  text.textChunks.clear();
  text.textChunks.emplace_back();
  for (std::optional<xml::XMLNode> child = parentNode.firstChild(); child;
       child = child->nextSibling()) {
    child->entityHandle().remove<components::TextChunkPositionComponent>();
  }
  if (auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>();
      budget != nullptr) {
    (void)budget->reserve(parent.entity(), 0, ParsedPayloadResourceBudget::Category::ProjectedText);
  }
  InvalidateTextLayoutIfPresent(parent);
  MarkDirty(parent, components::DirtyFlagsComponent::All);
}

void ResetOverLimitStylesheet(EntityHandle parent, StylesheetComponent& stylesheet, bool isCss) {
  stylesheet = stylesheet.withoutContents();
  stylesheet.text = RcString();
  if (isCss) {
    stylesheet.parseStylesheet("");
    stylesheet.disabled = false;
    MarkNeedsFullRebuild(parent);
  }
  if (auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>();
      budget != nullptr) {
    (void)budget->reserve(parent.entity(), 0, ParsedPayloadResourceBudget::Category::Stylesheet);
  }
}

void RefreshParentTextComponent(EntityHandle parent, const xml::XMLNode& parentNode,
                                const DirectTextStats& stats) {
  if (!TryReserveProjectedBytes(parent, stats,
                                ParsedPayloadResourceBudget::Category::ProjectedText)) {
    ResetOverLimitTextInTree(parent, parentNode);
    return;
  }
  auto& text = parent.get<components::TextComponent>();
  ProjectDirectText(text, parentNode, stats.bytes);
  InvalidateTextLayoutIfPresent(parent);
  MarkDirty(parent, components::DirtyFlagsComponent::All);
}

bool PreflightCssStylesheetBudget(ParsedPayloadResourceBudget& budget, Entity entity,
                                  std::size_t sourceBytes,
                                  std::optional<std::size_t> projectedSourceBytes) {
  const std::optional<std::size_t> preflightBytes =
      projectedSourceBytes.has_value()
          ? ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(sourceBytes,
                                                                          *projectedSourceBytes)
          : std::nullopt;
  if (!preflightBytes.has_value() ||
      !budget.canReserve(entity, *preflightBytes,
                         ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget.recordRejection();
    return false;
  }
  return true;
}

bool ReserveCssStylesheetBudget(ParsedPayloadResourceBudget& budget, Entity entity,
                                std::optional<std::size_t> projectedSourceBytes,
                                const StylesheetComponent& projected) {
  const auto& cssStats = projected.stylesheet.securityStats();
  const std::optional<std::size_t> retainedBytes =
      projectedSourceBytes.has_value()
          ? ParsedPayloadResourceBudget::estimateStylesheetBytes(
                *projectedSourceBytes, cssStats.componentValues, cssStats.declarations,
                cssStats.rules, projected.selectorCacheBytes())
          : std::nullopt;
  if (!retainedBytes.has_value()) {
    budget.recordRejection();
    return false;
  }
  return budget.reserve(entity, *retainedBytes, ParsedPayloadResourceBudget::Category::Stylesheet);
}

void RefreshCssStylesheetComponent(EntityHandle parent, const xml::XMLNode& parentNode,
                                   const DirectTextStats& stats) {
  auto& stylesheet = parent.get<components::StylesheetComponent>();
  auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>();
  if (stats.bytes == 0) {
    stylesheet = stylesheet.withoutContents();
    stylesheet.parseStylesheet("");
    stylesheet.disabled = false;
    if (budget != nullptr) {
      (void)budget->reserve(parent.entity(), 0, ParsedPayloadResourceBudget::Category::Stylesheet);
    }
    MarkNeedsFullRebuild(parent);
    return;
  }

  const std::optional<std::size_t> projectedSourceBytes =
      ParsedPayloadResourceBudget::estimateProjectedContentBytes(stats.bytes, stats.chunks);
  if (budget != nullptr &&
      !PreflightCssStylesheetBudget(*budget, parent.entity(), stats.bytes, projectedSourceBytes)) {
    ResetOverLimitStylesheet(parent, stylesheet, /*isCss=*/true);
    return;
  }

  const std::string rawText = CollectDirectText(parentNode, stats.bytes);
  StylesheetComponent projected = stylesheet.withoutContents();
  projected.parseStylesheet(std::string_view(rawText));
  if (budget != nullptr &&
      !ReserveCssStylesheetBudget(*budget, parent.entity(), projectedSourceBytes, projected)) {
    ResetOverLimitStylesheet(parent, stylesheet, /*isCss=*/true);
    return;
  }
  stylesheet = std::move(projected);
  MarkNeedsFullRebuild(parent);
}

void RefreshParentStylesheetComponent(EntityHandle parent, const xml::XMLNode& parentNode,
                                      const DirectTextStats& stats) {
  auto& stylesheet = parent.get<components::StylesheetComponent>();
  if (stylesheet.isCssType()) {
    RefreshCssStylesheetComponent(parent, parentNode, stats);
    return;
  }
  if (stats.bytes == 0) {
    ResetOverLimitStylesheet(parent, stylesheet, /*isCss=*/false);
    return;
  }
  if (!TryReserveProjectedBytes(parent, stats, ParsedPayloadResourceBudget::Category::Stylesheet)) {
    ResetOverLimitStylesheet(parent, stylesheet, /*isCss=*/false);
    return;
  }
  stylesheet = stylesheet.withoutContents();
  stylesheet.text = RcString(CollectDirectText(parentNode, stats.bytes));
}

bool IsProjectedContentRefreshSuppressed(const Registry& registry) {
  const auto* context = registry.ctx().find<const SVGDocumentContext>();
  return context != nullptr && context->suppressProjectedContentRefreshDepth > 0;
}

bool IsDescriptiveElement(EntityHandle parent) {
  if (parent.all_of<components::DescriptiveTextComponent>()) {
    return true;
  }
  const auto* elementType = parent.try_get<components::ElementTypeComponent>();
  if (elementType == nullptr) {
    return false;
  }
  const ElementType type = elementType->type();
  return type == ElementType::Title || type == ElementType::Desc || type == ElementType::Metadata;
}

bool StyleTracksDirectXmlText(EntityHandle parent, const xml::XMLNode& /*parentNode*/) {
  const auto* elementType = parent.try_get<components::ElementTypeComponent>();
  return elementType != nullptr && elementType->type() == ElementType::Style;
}

void ResetOverLimitDescriptiveText(EntityHandle parent) {
  if (auto* desc = parent.try_get<components::DescriptiveTextComponent>()) {
    desc->text = RcString();
  }
  if (auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>()) {
    (void)budget->reserve(parent.entity(), 0, ParsedPayloadResourceBudget::Category::ProjectedText);
  }
}

void RefreshParentDescriptiveTextComponent(EntityHandle parent, const xml::XMLNode& parentNode,
                                           const DirectTextStats& stats) {
  if (stats.bytes == 0) {
    ResetOverLimitDescriptiveText(parent);
    return;
  }
  if (!TryReserveProjectedBytes(parent, stats,
                                ParsedPayloadResourceBudget::Category::ProjectedText)) {
    ResetOverLimitDescriptiveText(parent);
    return;
  }
  parent.get_or_emplace<components::DescriptiveTextComponent>().text =
      RcString(CollectDirectText(parentNode, stats.bytes));
}

void RefreshParentStylesheetIfTracked(EntityHandle parent, const xml::XMLNode& parentNode,
                                      const DirectTextStats& stats) {
  if (stats.bytes > 0 || parent.all_of<components::StylesheetComponent>()) {
    (void)components::GetOrCreateStylesheet(parent);
    RefreshParentStylesheetComponent(parent, parentNode, stats);
  }
}

void RefreshParentProjectedContent(EntityHandle parent) {
  if (!parent.valid() || IsProjectedContentRefreshSuppressed(*parent.registry())) {
    return;
  }
  const auto parentNode = xml::XMLNode::TryCast(parent);
  if (!parentNode.has_value()) {
    return;
  }
  const bool isText = parent.all_of<components::TextComponent>();
  const bool isDescriptive = IsDescriptiveElement(parent);
  const bool isStyle = StyleTracksDirectXmlText(parent, *parentNode);
  if (!(isText || isDescriptive || isStyle)) {
    return;
  }
  const DirectTextStats stats = MeasureDirectText(*parentNode);
  if (isText) {
    RefreshParentTextComponent(parent, *parentNode, stats);
  }
  if (isDescriptive) {
    RefreshParentDescriptiveTextComponent(parent, *parentNode, stats);
  }
  if (isStyle) {
    RefreshParentStylesheetIfTracked(parent, *parentNode, stats);
  }
}

void RefreshParentTextIfNeeded(EntityHandle parent) {
  if (!parent.valid() || !parent.all_of<components::TextComponent>() ||
      IsProjectedContentRefreshSuppressed(*parent.registry())) {
    return;
  }
  if (const auto parentNode = xml::XMLNode::TryCast(parent)) {
    RefreshParentTextComponent(parent, *parentNode, MeasureDirectText(*parentNode));
  }
}

/// Invalidate \p parent after \p removed leaves it. Only element children feed structural
/// selectors and the render tree; a removed text or CDATA node changes at most the parent's text
/// content. A processing instruction can link a stylesheet. Other nodes change neither.
void MarkChildRemoved(EntityHandle parent, EntityHandle removed) {
  const auto xmlNode = xml::XMLNode::TryCast(removed);
  if (!xmlNode || xmlNode->type() == xml::XMLNode::Type::Element) {
    MarkNeedsFullRebuild(parent);
    MarkDirty(parent, components::DirtyFlagsComponent::All);
    return;
  }
  if ((xmlNode->type() == xml::XMLNode::Type::Data ||
       xmlNode->type() == xml::XMLNode::Type::CData)) {
    RefreshParentProjectedContent(parent);
    if (HasNonWhitespaceValue(removed)) {
      TreeMutation::InvalidateTextContentStyles(parent);
    }
  }
  if (parent.all_of<components::TextComponent>()) {
    MarkDirty(parent, components::DirtyFlagsComponent::All);
  }
  if (const auto* stylesheet = removed.try_get<StylesheetComponent>();
      stylesheet != nullptr && stylesheet->isDocumentLinkedStylesheet) {
    removed.remove<StylesheetComponent>();
    MarkNeedsFullRebuild(parent);
  }
}

/// Invalidate \p parent and \p child after \p child was inserted, and update the lifetime state.
void UpdateAfterInsertion(EntityHandle parent, EntityHandle child) {
  const auto xmlNode = xml::XMLNode::TryCast(child);
  if (!xmlNode || xmlNode->type() == xml::XMLNode::Type::Element) {
    MarkNeedsFullRebuild(parent);
    MarkDirty(parent, components::DirtyFlagsComponent::All);
    MarkDirtySubtree(child, components::DirtyFlagsComponent::All);
  } else {
    if (xmlNode->type() == xml::XMLNode::Type::Data ||
        xmlNode->type() == xml::XMLNode::Type::CData) {
      RefreshParentProjectedContent(parent);
      if (HasNonWhitespaceValue(child)) {
        TreeMutation::InvalidateTextContentStyles(parent);
      }
    }
    if (parent.all_of<components::TextComponent>()) {
      MarkDirty(parent, components::DirtyFlagsComponent::All);
    }
  }
  AdoptParentLifetime(parent, child);
  BumpMutationRevision(parent);
}

void CheckReferenceChild(EntityHandle parent, EntityHandle referenceNode) {
  if (!referenceNode) {
    return;
  }

  CheckValid(referenceNode, "referenceNode is invalid");
  CheckSameRegistry(parent, referenceNode);
  UTILS_RELEASE_ASSERT_MSG(ParentOf(referenceNode) == parent.entity(),
                           "referenceNode must be a child of parent");
}

}  // namespace

void TreeMutation::SetValue(EntityHandle node, const RcStringOrRef& value) {
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(node);
  if (const auto* current = node.try_get<donner::xml::components::XMLValueComponent>();
      current && std::string_view(current->value) == std::string_view(value)) {
    return;
  }
  const auto parent = TextValueParent(node);
  const bool hadText = HasNonWhitespaceValue(node);
  donner::components::TreeMutationContext::DefaultSetValue(node, value);
  if (parent) {
    RefreshParentProjectedContent(*parent);
    BumpMutationRevision(*parent);
    if (hadText != HasNonWhitespaceValue(node)) {
      InvalidateTextContentStyles(*parent);
    }
  }
}

void TreeMutation::InvalidateTextContentStyles(EntityHandle element) {
  const auto stylesheets = element.registry()->view<StylesheetComponent>();
  if (std::none_of(stylesheets.begin(), stylesheets.end(), [&stylesheets](Entity entity) {
        const auto& stylesheet = stylesheets.get<StylesheetComponent>(entity);
        return stylesheet.isActive() && stylesheet.dependencySummary.dependsOnTextContent();
      })) {
    return;
  }

  MarkNeedsFullRebuild(element);
  MarkDirty(element, components::DirtyFlagsComponent::All);
}

void TreeMutation::InsertBefore(EntityHandle parent, EntityHandle newNode,
                                EntityHandle referenceNode) {
  CheckCanInsert(parent, newNode);
  CheckReferenceChild(parent, referenceNode);
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(parent);

  const Entity oldParent = ParentOf(newNode);
  const bool movingTextNode = IsTextDataNode(newNode);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newNode);
  MarkOldParentDirty(newNode);

  parent.get<donner::components::TreeComponent>().insertBefore(
      *parent.registry(), newNode.entity(), referenceNode ? referenceNode.entity() : entt::null);
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  if (!SplitDirectTextAtInsertedChild(newNode)) {
    RefreshParentTextIfNeeded(parent);
  }
  UpdateAfterInsertion(parent, newNode);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
}

void TreeMutation::AppendChild(EntityHandle parent, EntityHandle child) {
  CheckCanInsert(parent, child);
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(parent);

  const Entity oldParent = ParentOf(child);
  const bool movingTextNode = IsTextDataNode(child);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(child);
  MarkOldParentDirty(child);

  parent.get<donner::components::TreeComponent>().appendChild(*parent.registry(), child.entity());
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  if (!SplitDirectTextAtInsertedChild(child)) {
    RefreshParentTextIfNeeded(parent);
  }
  UpdateAfterInsertion(parent, child);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
}

void TreeMutation::ReplaceChild(EntityHandle parent, EntityHandle newChild, EntityHandle oldChild) {
  CheckCanInsert(parent, newChild);
  CheckValid(oldChild, "oldChild is invalid");
  CheckSameRegistry(parent, oldChild);
  UTILS_RELEASE_ASSERT_MSG(ParentOf(oldChild) == parent.entity(),
                           "oldChild must be a child of parent");
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(parent);

  const Entity oldParent = ParentOf(newChild);
  const bool movingTextNode = IsTextDataNode(newChild);
  const bool replacingTextNode = movingTextNode || IsTextDataNode(oldChild);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newChild);
  const auto leftByOldChild = NodeLifetimeCollector::NeighborInDetachedTree(oldChild);
  MarkOldParentDirty(newChild);

  parent.get<donner::components::TreeComponent>().replaceChild(
      *parent.registry(), newChild.entity(), oldChild.entity());
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  if (replacingTextNode) {
    RefreshParentProjectedContent(parent);
  }
  if (!SplitDirectTextAtReplacedChild(newChild, oldChild) && !replacingTextNode) {
    RefreshParentTextIfNeeded(parent);
  }

  MarkNeedsFullRebuild(parent);
  MarkDirty(parent, components::DirtyFlagsComponent::All);
  MarkDirtySubtree(newChild, components::DirtyFlagsComponent::All);
  AdoptParentLifetime(parent, newChild);
  if (newChild.entity() != oldChild.entity()) {
    MarkDetachedSubtree(oldChild);
  }
  BumpMutationRevision(parent);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), leftByOldChild);
  if (newChild.entity() != oldChild.entity()) {
    NodeLifetimeCollector::CollectRemoved(oldChild);
  }
}

void TreeMutation::RemoveChild(EntityHandle parent, EntityHandle child) {
  CheckValid(parent, "parent is invalid");
  CheckValid(child, "child is invalid");
  CheckSameRegistry(parent, child);
  UTILS_RELEASE_ASSERT_MSG(ParentOf(child) == parent.entity(), "child must be a child of parent");
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(parent);

  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(child);
  parent.get<donner::components::TreeComponent>().removeChild(*parent.registry(), child.entity());

  MarkChildRemoved(parent, child);
  MarkDetachedSubtree(child);
  BumpMutationRevision(parent);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
  NodeLifetimeCollector::CollectRemoved(child);
}

void TreeMutation::Remove(EntityHandle entity) {
  CheckValid(entity, "entity is invalid");
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(entity);

  const Entity parentEntity = ParentOf(entity);
  if (parentEntity == entt::null) {
    return;
  }

  EntityHandle parent(*entity.registry(), parentEntity);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(entity);
  entity.get<donner::components::TreeComponent>().remove(*entity.registry());

  MarkChildRemoved(parent, entity);
  MarkDetachedSubtree(entity);
  BumpMutationRevision(parent);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
  NodeLifetimeCollector::CollectRemoved(entity);
}

void TreeMutation::ReplaceElementKeepingChildren(EntityHandle oldElement, EntityHandle newElement) {
  CheckValid(oldElement, "oldElement is invalid");
  CheckValid(newElement, "newElement is invalid");
  CheckSameRegistry(oldElement, newElement);
  UTILS_RELEASE_ASSERT_MSG(oldElement.entity() != newElement.entity(),
                           "Cannot replace an element with itself");
  [[maybe_unused]] std::optional<DocumentWriteAccess> access = AcquireWriteAccess(oldElement);

  Registry& reg = *oldElement.registry();
  auto& oldTree = oldElement.get<donner::components::TreeComponent>();
  auto& newTree = newElement.get<donner::components::TreeComponent>();
  const Entity parentEntity = oldTree.parent();
  const Entity nextSibling = oldTree.nextSibling();
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newElement);
  const auto leftByOldElement = NodeLifetimeCollector::NeighborInDetachedTree(oldElement);

  while (oldTree.firstChild() != entt::null) {
    const Entity child = oldTree.firstChild();
    oldTree.removeChild(reg, child);
    newTree.appendChild(reg, child);
  }

  if (parentEntity != entt::null) {
    EntityHandle parent(reg, parentEntity);
    auto& parentTree = parent.get<donner::components::TreeComponent>();
    parentTree.insertBefore(reg, newElement.entity(), nextSibling);
    parentTree.removeChild(reg, oldElement.entity());
    (void)SplitDirectTextAtReplacedChild(newElement, oldElement);
    AdoptParentLifetime(parent, newElement);
    MarkNeedsFullRebuild(parent);
    MarkDirty(parent, components::DirtyFlagsComponent::All);
  } else {
    MarkNeedsFullRebuild(newElement);
  }

  MarkDirtySubtree(newElement, components::DirtyFlagsComponent::All);
  MarkDetachedSubtree(oldElement);
  BumpMutationRevision(newElement);
  NodeLifetimeCollector::CollectLeft(reg, left);
  NodeLifetimeCollector::CollectLeft(reg, leftByOldElement);
  NodeLifetimeCollector::CollectRemoved(oldElement);
}

}  // namespace donner::svg::components
