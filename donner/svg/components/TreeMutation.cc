#include "donner/svg/components/TreeMutation.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

#include "donner/base/Utils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/svg/components/AttributePayload.h"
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
#include "donner/svg/components/events/FocusContext.h"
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

void CheckCanInsert(EntityHandle parent, EntityHandle newNode) {
  CheckValid(parent, "parent is invalid");
  CheckValid(newNode, "newNode is invalid");
  CheckSameRegistry(parent, newNode);
  UTILS_RELEASE_ASSERT_MSG(parent.entity() != newNode.entity(),
                           "Cannot insert an entity as a child of itself");
  if (newNode.get<donner::components::TreeComponent>().firstChild() != entt::null) {
    UTILS_RELEASE_ASSERT_MSG(!donner::components::StepsUpToAncestor(
                                 *parent.registry(), parent.entity(), newNode.entity()),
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

/// Get write access for one change of the tree, which counts as one revision unless it is a part of
/// a larger change.
std::optional<DocumentMutationBatch> BeginChange(EntityHandle handle) {
  auto* context = handle.registry()->ctx().find<components::SVGDocumentContext>();
  if (context == nullptr) {
    return std::nullopt;
  }

  return context->mutationBatch();
}

/// Call \p func for \p root and everything in it, and count the visits in
/// \ref RenderTreeState::Counters::replacedSubtreeVisits.
template <typename Func>
void ForSubtreeInclusive(EntityHandle root, const Func& func) {
  std::uint64_t visits = 0;
  donner::components::ForAllChildrenRecursive(root, [&](EntityHandle node) {
    ++visits;
    func(node);
  });
  if (auto* renderState = root.registry()->ctx().find<components::RenderTreeState>()) {
    renderState->counters.replacedSubtreeVisits += visits;
  }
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
  const Entity focused = FocusedElement(*root.registry());
  ForSubtreeInclusive(root, [detachedNodeState, focused](EntityHandle node) {
    // SPEC: DOM, section 4.2.3 (Mutation algorithms): inserting a node that has a parent removes it
    // first, and an element that is removed loses the focus.
    if (node.entity() == focused) {
      ClearFocus(*node.registry());
    }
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
    UpdateAttributeRoomTag(node);
    if (node.all_of<ElementTypeComponent>()) {
      (void)ReserveAttributes(node);
    }
  });
  UpdateCurrentViewInSubtree(root);
}

void MarkDetachedSubtree(EntityHandle root, Entity detachedRoot) {
  DetachedNodeState* detachedNodeState = FindDetachedNodeState(*root.registry());
  const Entity focused = FocusedElement(*root.registry());
  ForSubtreeInclusive(root, [detachedNodeState, detachedRoot, focused](EntityHandle node) {
    if (node.entity() == focused) {
      ClearFocus(*node.registry());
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
    UpdateAttributeRoomTag(node);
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

/// The most texts and child elements that the text of \p element can have. Other contents than a
/// \ref TextComponent have no such limit here.
std::size_t MaximumTextParts(EntityHandle element) {
  const auto* context = element.registry()->ctx().find<const SVGDocumentContext>();
  return context != nullptr && element.all_of<components::TextComponent>()
             ? context->maximumContentProjectionChunks
             : std::numeric_limits<std::size_t>::max();
}

struct DirectTextStats {
  std::size_t bytes = 0;
  std::size_t chunks = 0;    ///< Text and CDATA nodes.
  std::size_t elements = 0;  ///< Child elements.
};

/// Let the refused contents of \p parent be read again after its children changed, see \ref
/// ParsedPayloadResourceBudget::noteContentsOverOtherLimit.
void ForgetOtherLimit(Registry& registry, Entity parent) {
  if (auto* budget = registry.ctx().find<ParsedPayloadResourceBudget>()) {
    budget->forgetOtherLimit(parent);
  }
}

/// Update the \ref TextPartsOverLimitComponent of \p parent after \p child was added or removed.
/// Call it for each parent that a change affects, before the text of any of them is read.
void UpdatePartsOverLimit(Registry& registry, Entity parent, EntityHandle child, bool added) {
  ForgetOtherLimit(registry, parent);
  auto* overLimit =
      parent != entt::null ? registry.try_get<TextPartsOverLimitComponent>(parent) : nullptr;
  if (overLimit == nullptr || !(SplitsDirectText(child) || IsTextDataNode(child))) {
    return;
  }
  overLimit->parts = added ? overLimit->parts + 1 : overLimit->parts - 1;
  if (overLimit->parts <= MaximumTextParts(EntityHandle(registry, parent))) {
    registry.remove<TextPartsOverLimitComponent>(parent);
  }
}

/// Measure the text of \p parent. This reads all children. For a \ref TextComponent with too many
/// parts, the result has only their number, and later calls read none.
DirectTextStats MeasureDirectText(EntityHandle parent) {
  if (const auto* overLimit = parent.try_get<TextPartsOverLimitComponent>()) {
    return {.chunks = overLimit->parts};
  }
  Registry& registry = *parent.registry();
  DirectTextStats stats;
  auto* mutations = registry.ctx().find<donner::components::TreeMutationContext>();
  const std::size_t maximumParts = MaximumTextParts(parent);
  for (Entity current = parent.get<donner::components::TreeComponent>().firstChild();
       current != entt::null && stats.chunks + stats.elements <= maximumParts;
       current = registry.get<donner::components::TreeComponent>(current).nextSibling()) {
    const EntityHandle child(registry, current);
    if (mutations != nullptr) {
      ++mutations->textSiblingsRead;
    }
    if (SplitsDirectText(child)) {
      ++stats.elements;
    } else if (IsTextDataNode(child)) {
      ++stats.chunks;
      stats.bytes += TextNodeValue(child).value_or(RcString()).size();
    }
  }
  if (stats.chunks + stats.elements > maximumParts) {
    CountPartsOverLimit(parent, maximumParts);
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

bool IsProjectedContentRefreshSuppressed(const Registry& registry) {
  const auto* context = registry.ctx().find<const SVGDocumentContext>();
  return context != nullptr && context->suppressProjectedContentRefreshDepth > 0;
}

bool HasTreeObserver(const Registry& registry) {
  const auto* mutations = registry.ctx().find<const donner::components::TreeMutationContext>();
  return mutations != nullptr && mutations->hasObserver();
}

/// Set whether the text of \p parent is right after a change of its children.
void SetTextIsCurrent(EntityHandle parent, bool isCurrent) {
  if (auto* mutations = parent.registry()->ctx().find<donner::components::TreeMutationContext>()) {
    mutations->parentWithCurrentText = isCurrent ? parent.entity() : entt::null;
  }
}

/// The number of texts and child elements that \p reservedBytes of the element \p parent are for,
/// or `std::nullopt` if the bytes do not belong to its current text.
std::optional<std::size_t> ReservedTextParts(EntityHandle parent, std::size_t reservedBytes) {
  const std::size_t textBytes = parent.get<components::TextComponent>().text.size();
  const std::size_t partBytes =
      ParsedPayloadResourceBudget::estimateProjectedContentBytes(0, 1).value();
  if (reservedBytes <= textBytes || (reservedBytes - textBytes) % partBytes != 0) {
    return std::nullopt;
  }
  return (reservedBytes - textBytes) / partBytes;
}

/// Reserve the bytes for the text of \p parent, which has one child element more or less.
/// @return False if nothing was reserved, because the children have to be read.
bool TryReserveChangedChild(EntityHandle parent, bool added) {
  constexpr auto kCategory = ParsedPayloadResourceBudget::Category::ProjectedText;
  auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>();
  if (budget == nullptr) {
    return false;
  }
  const std::optional<std::size_t> before =
      ReservedTextParts(parent, budget->reservedBytes(parent.entity(), kCategory));
  if (!before.has_value()) {
    return false;
  }
  const std::size_t parts = added ? *before + 1 : *before - 1;
  const std::optional<std::size_t> bytes =
      ParsedPayloadResourceBudget::estimateProjectedContentBytes(
          parent.get<components::TextComponent>().text.size(), parts);
  return parts <= MaximumTextParts(parent) && bytes.has_value() &&
         budget->canReserve(parent.entity(), *bytes, kCategory) &&
         budget->reserve(parent.entity(), *bytes, kCategory);
}

void ResetOverLimitTextInTree(EntityHandle parent) {
  auto& text = parent.get<components::TextComponent>();
  if (!text.text.empty() || text.textChunks.size() > 1) {
    text.text = RcString();
    text.textChunks.clear();
    donner::components::ForAllChildren(
        parent, [](EntityHandle child) { child.remove<components::TextChunkPositionComponent>(); });
  }
  if (text.textChunks.empty()) {
    text.textChunks.emplace_back();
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

void RefreshParentTextComponent(EntityHandle parent, const DirectTextStats& stats) {
  const DirectTextStats parts{.bytes = stats.bytes, .chunks = stats.chunks + stats.elements};
  if (parts.chunks > MaximumTextParts(parent) ||
      !TryReserveProjectedBytes(parent, parts,
                                ParsedPayloadResourceBudget::Category::ProjectedText)) {
    ResetOverLimitTextInTree(parent);
    return;
  }
  auto& text = parent.get<components::TextComponent>();
  ProjectDirectText(text, parent, stats.bytes);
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
    budget.recordRefusal(entity, ParsedPayloadResourceBudget::Category::Stylesheet);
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
  // INVARIANT: The text is kept as one string, so it counts as one chunk for any number of nodes.
  if (!TryReserveProjectedBytes(parent, {.bytes = stats.bytes, .chunks = 1},
                                ParsedPayloadResourceBudget::Category::Stylesheet)) {
    ResetOverLimitStylesheet(parent, stylesheet, /*isCss=*/false);
    return;
  }
  stylesheet = stylesheet.withoutContents();
  stylesheet.text = RcString(CollectDirectText(parentNode, stats.bytes));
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
  if (!parent.valid()) {
    return;
  }
  SetTextIsCurrent(parent, false);
  if (IsProjectedContentRefreshSuppressed(*parent.registry())) {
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
  const DirectTextStats stats = MeasureDirectText(parent);
  if (isText) {
    RefreshParentTextComponent(parent, stats);
  }
  if (isDescriptive) {
    RefreshParentDescriptiveTextComponent(parent, *parentNode, stats);
  }
  if (isStyle) {
    RefreshParentStylesheetIfTracked(parent, *parentNode, stats);
  }
}

void RefreshParentTextIfNeeded(EntityHandle parent) {
  if (!parent.valid() || !parent.all_of<components::TextComponent>()) {
    return;
  }
  SetTextIsCurrent(parent, false);
  if (!IsProjectedContentRefreshSuppressed(*parent.registry())) {
    RefreshParentTextComponent(parent, MeasureDirectText(parent));
  }
}

/// Update the bytes that \p parent reserves for its text after its child \p child was added or
/// removed. A child element splits the text, but it does not change it, so the other children are
/// only read if nothing was reserved for them, or if there is no room for the new number.
void CountChildElement(EntityHandle parent, EntityHandle child, bool added) {
  SetTextIsCurrent(parent, false);
  if (!parent.all_of<components::TextComponent>() || !SplitsDirectText(child)) {
    return;
  }
  if (TryReserveChangedChild(parent, added)) {
    SetTextIsCurrent(parent, !IsProjectedContentRefreshSuppressed(*parent.registry()));
  } else if (!HasTreeObserver(*parent.registry())) {
    // INVARIANT: Do not read the children here if there is an observer. The text is not marked as
    // current, so \ref TreeModelHooks::applyContents reads them.
    RefreshParentTextIfNeeded(parent);
  }
}

/// Like \ref CountChildElement, after \p newChild replaced \p oldChild. The parent of \p newChild
/// was \p oldParent, if it had one.
void CountReplacedChild(EntityHandle parent, EntityHandle newChild, EntityHandle oldChild,
                        Entity oldParent) {
  if (newChild == oldChild) {
    return;
  }
  if (oldParent != entt::null) {
    CountChildElement(EntityHandle(*parent.registry(), oldParent), newChild, /*added=*/false);
  }
  CountChildElement(parent, oldChild, /*added=*/false);
  CountChildElement(parent, newChild, /*added=*/true);
}

/// Update the text of the parents after \p child was moved from \p oldParent, if it had one, to
/// \p parent.
void UpdateTextAfterInsertion(EntityHandle parent, EntityHandle child, Entity oldParent) {
  if (oldParent != entt::null) {
    CountChildElement(EntityHandle(*parent.registry(), oldParent), child, /*added=*/false);
  }
  if (SplitDirectTextAtInsertedChild(child)) {
    CountChildElement(parent, child, /*added=*/true);
  } else {
    RefreshParentTextIfNeeded(parent);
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

/// Reserve the bytes of \p child, a text node that was inserted into \p parent. The caller changes
/// the text that \p parent uses, since an element without an XML node does not read it here. If
/// \p parent has too many parts or there is no room, it uses no text. It then has a \ref
/// TextPartsOverLimitComponent or is in \ref ParsedPayloadResourceBudget::refusedContents.
void CountTextOfElementWithoutNode(EntityHandle parent, EntityHandle child) {
  constexpr auto kCategory = ParsedPayloadResourceBudget::Category::ProjectedText;
  auto* budget = parent.registry()->ctx().find<ParsedPayloadResourceBudget>();
  if (budget == nullptr || !parent.all_of<components::TextComponent>() ||
      xml::XMLNode::TryCast(parent).has_value() ||
      IsProjectedContentRefreshSuppressed(*parent.registry())) {
    return;
  }
  const std::size_t reserved = budget->reservedBytes(parent.entity(), kCategory);
  if (!parent.all_of<TextPartsOverLimitComponent>() &&
      ReservedTextParts(parent, reserved).value_or(0) >= MaximumTextParts(parent)) {
    CountPartsOverLimit(parent, MaximumTextParts(parent));
  }
  const std::size_t size = TextNodeValue(child).value_or(RcString()).size();
  const std::size_t bytes =
      ParsedPayloadResourceBudget::estimateProjectedContentBytes(reserved + size, 1)
          .value_or(std::numeric_limits<std::size_t>::max());
  if (parent.all_of<TextPartsOverLimitComponent>() ||
      budget->refusedContents().contains(parent.entity()) ||
      !budget->reserve(parent.entity(), bytes, kCategory)) {
    ResetOverLimitTextInTree(parent);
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
      CountTextOfElementWithoutNode(parent, child);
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
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(node);
  SetTextIsCurrent(node, false);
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

void TreeMutation::UpdateTextOfCopy(EntityHandle source, EntityHandle copy) {
  if (!source.all_of<components::TextComponent>()) {
    return;
  }
  const DirectTextStats stats = MeasureDirectText(source);
  if (stats.chunks + stats.elements > MaximumTextParts(source)) {
    RefreshParentTextIfNeeded(copy);
  }
}

void TreeMutation::InvalidateTextContentStyles(EntityHandle element) {
  if (auto* context = element.registry()->ctx().find<SVGDocumentContext>()) {
    if (context->skipTextContentStylesDepth > 0) {
      return;
    }
    ++context->textContentStyleChecks;
  }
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
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(parent);

  const Entity oldParent = ParentOf(newNode);
  const bool movingTextNode = IsTextDataNode(newNode);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newNode);
  MarkOldParentDirty(newNode);

  parent.get<donner::components::TreeComponent>().insertBefore(
      *parent.registry(), newNode.entity(), referenceNode ? referenceNode.entity() : entt::null);
  UpdatePartsOverLimit(*parent.registry(), parent.entity(), newNode, /*added=*/true);
  UpdatePartsOverLimit(*parent.registry(), oldParent, newNode, /*added=*/false);
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  UpdateTextAfterInsertion(parent, newNode, oldParent);
  UpdateAfterInsertion(parent, newNode);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
}

void TreeMutation::AppendChild(EntityHandle parent, EntityHandle child) {
  CheckCanInsert(parent, child);
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(parent);

  const Entity oldParent = ParentOf(child);
  const bool movingTextNode = IsTextDataNode(child);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(child);
  MarkOldParentDirty(child);

  parent.get<donner::components::TreeComponent>().appendChild(*parent.registry(), child.entity());
  UpdatePartsOverLimit(*parent.registry(), parent.entity(), child, /*added=*/true);
  UpdatePartsOverLimit(*parent.registry(), oldParent, child, /*added=*/false);
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  UpdateTextAfterInsertion(parent, child, oldParent);
  UpdateAfterInsertion(parent, child);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
}

void TreeMutation::ReplaceChild(EntityHandle parent, EntityHandle newChild, EntityHandle oldChild) {
  CheckCanInsert(parent, newChild);
  CheckValid(oldChild, "oldChild is invalid");
  CheckSameRegistry(parent, oldChild);
  UTILS_RELEASE_ASSERT_MSG(ParentOf(oldChild) == parent.entity(),
                           "oldChild must be a child of parent");
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(parent);

  const Entity oldParent = ParentOf(newChild);
  const bool movingTextNode = IsTextDataNode(newChild);
  const bool replacingTextNode = movingTextNode || IsTextDataNode(oldChild);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newChild);
  const auto leftByOldChild = NodeLifetimeCollector::NeighborInDetachedTree(oldChild);
  MarkOldParentDirty(newChild);

  parent.get<donner::components::TreeComponent>().replaceChild(
      *parent.registry(), newChild.entity(), oldChild.entity());
  if (newChild != oldChild) {
    UpdatePartsOverLimit(*parent.registry(), parent.entity(), newChild, /*added=*/true);
    UpdatePartsOverLimit(*parent.registry(), oldParent, newChild, /*added=*/false);
    UpdatePartsOverLimit(*parent.registry(), parent.entity(), oldChild, /*added=*/false);
  }
  // INVARIANT: This comes before the text can be read again, which finds the place of each child.
  const bool splitsText = SplitDirectTextAtReplacedChild(newChild, oldChild);
  CountReplacedChild(parent, newChild, oldChild, oldParent);
  if (movingTextNode && oldParent != entt::null && oldParent != parent.entity()) {
    RefreshParentProjectedContent(EntityHandle(*parent.registry(), oldParent));
  }
  if (replacingTextNode) {
    RefreshParentProjectedContent(parent);
  }
  if (!splitsText && !replacingTextNode) {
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
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(parent);

  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(child);
  parent.get<donner::components::TreeComponent>().removeChild(*parent.registry(), child.entity());
  UpdatePartsOverLimit(*parent.registry(), parent.entity(), child, /*added=*/false);

  CountChildElement(parent, child, /*added=*/false);
  MarkChildRemoved(parent, child);
  MarkDetachedSubtree(child);
  BumpMutationRevision(parent);
  NodeLifetimeCollector::CollectLeft(*parent.registry(), left);
  NodeLifetimeCollector::CollectRemoved(child);
}

void TreeMutation::Remove(EntityHandle entity) {
  CheckValid(entity, "entity is invalid");
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(entity);

  const Entity parentEntity = ParentOf(entity);
  if (parentEntity == entt::null) {
    return;
  }

  EntityHandle parent(*entity.registry(), parentEntity);
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(entity);
  entity.get<donner::components::TreeComponent>().remove(*entity.registry());
  UpdatePartsOverLimit(*entity.registry(), parentEntity, entity, /*added=*/false);

  CountChildElement(parent, entity, /*added=*/false);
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
  [[maybe_unused]] const std::optional<DocumentMutationBatch> change = BeginChange(oldElement);

  Registry& reg = *oldElement.registry();
  auto& oldTree = oldElement.get<donner::components::TreeComponent>();
  auto& newTree = newElement.get<donner::components::TreeComponent>();
  const Entity parentEntity = oldTree.parent();
  const Entity nextSibling = oldTree.nextSibling();
  const Entity oldParent = newTree.parent();
  const auto left = NodeLifetimeCollector::NeighborInDetachedTree(newElement);
  const auto leftByOldElement = NodeLifetimeCollector::NeighborInDetachedTree(oldElement);

  while (oldTree.firstChild() != entt::null) {
    const Entity child = oldTree.firstChild();
    oldTree.removeChild(reg, child);
    newTree.appendChild(reg, child);
  }
  oldElement.remove<TextPartsOverLimitComponent>();
  newElement.remove<TextPartsOverLimitComponent>();
  ForgetOtherLimit(reg, oldElement.entity());
  ForgetOtherLimit(reg, newElement.entity());

  if (parentEntity != entt::null) {
    EntityHandle parent(reg, parentEntity);
    auto& parentTree = parent.get<donner::components::TreeComponent>();
    parentTree.insertBefore(reg, newElement.entity(), nextSibling);
    parentTree.removeChild(reg, oldElement.entity());
    UpdatePartsOverLimit(reg, oldParent, newElement, /*added=*/false);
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
