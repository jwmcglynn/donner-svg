#include "donner/svg/SVGStyleElement.h"

#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/ElementText.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/TreeMutation.h"
#include "donner/svg/components/style/SelectorContent.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg {

namespace {

bool PreflightStylesheetBudget(components::ParsedPayloadResourceBudget& budget, Entity entity,
                               std::size_t sourceBytes,
                               std::optional<std::size_t> projectedSourceBytes) {
  const std::optional<std::size_t> preflightBytes =
      projectedSourceBytes.has_value()
          ? components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(
                sourceBytes, *projectedSourceBytes)
          : std::nullopt;
  if (!preflightBytes.has_value() ||
      !budget.canReserve(entity, *preflightBytes,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget.recordRejection();
    return false;
  }
  return true;
}

std::optional<std::size_t> EstimateStylesheetRetainedBytes(
    std::optional<std::size_t> projectedSourceBytes,
    const components::StylesheetComponent& projected) {
  if (!projectedSourceBytes.has_value()) {
    return std::nullopt;
  }
  const auto& stats = projected.stylesheet.securityStats();
  return components::ParsedPayloadResourceBudget::estimateStylesheetBytes(
      *projectedSourceBytes, stats.componentValues, stats.declarations, stats.rules,
      projected.selectorCacheBytes());
}

bool CanReserveStylesheetBytes(components::ParsedPayloadResourceBudget* budget, Entity entity,
                               std::optional<std::size_t> retainedBytes) {
  if (budget == nullptr) {
    return true;
  }
  if (!retainedBytes.has_value() ||
      !budget->canReserve(entity, *retainedBytes,
                          components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget->recordRejection();
    return false;
  }
  return true;
}

/// Whether a limit refused the style sheet of \p entity, so that it has no rules in use.
bool IsStylesheetRefused(const components::ParsedPayloadResourceBudget* budget, Entity entity) {
  return budget != nullptr && budget->refusedContents().contains(entity);
}

std::optional<std::size_t> EstimateNonCssStyleBytes(std::string_view style) {
  return style.empty() ? std::optional<std::size_t>(0)
                       : components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(
                             style.size(), 1);
}

}  // namespace

SVGStyleElement SVGStyleElement::CreateOn(EntityHandle handle) {
  CreateEntityOn(handle, Tag, Type);
  handle.emplace<components::RenderingBehaviorComponent>(
      components::RenderingBehavior::Nonrenderable);
  return SVGStyleElement(handle);
}

RcString SVGStyleElement::stylesheetType() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  const auto* stylesheetComponent = handle_.try_get<components::StylesheetComponent>();
  return stylesheetComponent != nullptr ? stylesheetComponent->type : RcString();
}

void SVGStyleElement::setType(const RcStringOrRef& type) {
  (void)setAttribute("type", type);
}

void AppendStyleDataNode(EntityHandle handle, std::string_view style) {
  if (style.empty()) {
    return;
  }
  xml::XMLDocument xmlDoc = xml::internal::EnsureXMLDocumentFromRegistry(
      handle.registry()->ctx().get<components::SVGDocumentContext>().sharedRegistry());
  xml::XMLNode data = xml::XMLNode::CreateDataNode(xmlDoc, style);
  components::TreeMutation::AppendChild(handle, data.entityHandle());
}

bool ReplaceStyleDataNodes(EntityHandle handle, std::string_view style) {
  const auto* treeCtx = handle.registry()->ctx().find<donner::components::TreeMutationContext>();
  if (treeCtx == nullptr || !treeCtx->hasObserver()) {
    components::ResetSelectorTextContent(handle);
    AppendStyleDataNode(handle, style);
    return true;
  }
  std::vector<donner::components::TreeChange> group;
  if (const std::optional<xml::XMLNode> elementNode = xml::XMLNode::TryCast(handle)) {
    for (std::optional<xml::XMLNode> child = elementNode->firstChild(); child.has_value();
         child = child->nextSibling()) {
      if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
        group.push_back(donner::components::TreeChange::RemoveNode(handle, child->entityHandle()));
      }
    }
  }
  return details::ExecuteChangesAndAppendText(handle, std::move(group), RcString(style))
      .has_value();
}

void ReserveZeroStylesheetBudget(Registry& registry, Entity entity) {
  if (auto* budget = registry.ctx().find<components::ParsedPayloadResourceBudget>()) {
    (void)budget->reserve(entity, 0, components::ParsedPayloadResourceBudget::Category::Stylesheet);
  }
}

bool SetNonCssStyleContents(EntityHandle handle, components::StylesheetComponent& stylesheet,
                            components::ParsedPayloadResourceBudget* budget,
                            std::string_view style) {
  const std::optional<std::size_t> nonCssBytes = EstimateNonCssStyleBytes(style);
  if (!CanReserveStylesheetBytes(budget, handle.entity(), nonCssBytes) ||
      !ReplaceStyleDataNodes(handle, style)) {
    return false;
  }
  if (budget != nullptr) {
    (void)budget->reserve(handle.entity(), *nonCssBytes,
                          components::ParsedPayloadResourceBudget::Category::Stylesheet);
  }
  stylesheet = stylesheet.withoutContents();
  stylesheet.text = RcString(style);
  components::RenderingContext(*handle.registry()).invalidateRenderTree();
  return true;
}

void SVGStyleElement::setContents(std::string_view style) {
  DocumentWriteAccess contentsAccess = handle_.writeAccess();
  DocumentMutationBatch mutation(contentsAccess.documentState(), true);
  auto& stylesheetComponent = components::GetOrCreateStylesheet(unsafeEntityHandle());
  auto* budget = handle_.registry()->ctx().find<components::ParsedPayloadResourceBudget>();
  components::ScopedSuppressProjectedContentRefresh suppressRefresh(*handle_.registry());
  if (!stylesheetComponent.isCssType()) {
    if (!SetNonCssStyleContents(unsafeEntityHandle(), stylesheetComponent, budget, style)) {
      mutation.cancel();
    }
    return;
  }

  if (style.empty()) {
    if (!ReplaceStyleDataNodes(unsafeEntityHandle(), style)) {
      mutation.cancel();
      return;
    }
    stylesheetComponent.parseStylesheet(style);
    stylesheetComponent.disabled = false;
    ReserveZeroStylesheetBudget(*handle_.registry(), handle_.entity());
    components::RenderingContext(*handle_.registry()).invalidateRenderTree();
    return;
  }
  const std::optional<std::size_t> projectedSourceBytes =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(style.size(), 1);
  if (budget != nullptr &&
      !PreflightStylesheetBudget(*budget, handle_.entity(), style.size(), projectedSourceBytes)) {
    mutation.cancel();
    return;
  }

  components::StylesheetComponent projected = stylesheetComponent.withoutContents();
  projected.parseStylesheet(style);

  const std::optional<std::size_t> retainedBytes =
      EstimateStylesheetRetainedBytes(projectedSourceBytes, projected);
  if (!CanReserveStylesheetBytes(budget, handle_.entity(), retainedBytes) ||
      !ReplaceStyleDataNodes(unsafeEntityHandle(), style)) {
    mutation.cancel();
    return;
  }
  if (budget != nullptr) {
    (void)budget->reserve(handle_.entity(), *retainedBytes,
                          components::ParsedPayloadResourceBudget::Category::Stylesheet);
  }
  stylesheetComponent = std::move(projected);
  components::RenderingContext(*handle_.registry()).invalidateRenderTree();
}

RcString SVGStyleElement::contents() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  const auto* stylesheetComponent = handle_.try_get<components::StylesheetComponent>();
  return stylesheetComponent != nullptr && stylesheetComponent->isCssType()
             ? stylesheetComponent->text
             : RcString();
}

SVGStyleElement::Rules SVGStyleElement::rules() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  const auto* stylesheet = handle_.try_get<components::StylesheetComponent>();
  if (stylesheet == nullptr || !stylesheet->isCssType()) {
    return {};
  }
  return {stylesheet->ownRules().value_or(stylesheet->text), stylesheet->contentId()};
}

std::optional<std::uint64_t> SVGStyleElement::setRules(std::string_view rules) {
  DocumentWriteAccess rulesAccess = handle_.writeAccess();
  auto* budget = handle_.registry()->ctx().find<components::ParsedPayloadResourceBudget>();
  // INVARIANT: Refuse rules for a sheet that was lost to a limit. New rules would reserve bytes,
  // and the sheet would no longer count as lost, although its own rules are still missing.
  if (!isCssType() || IsStylesheetRefused(budget, handle_.entity())) {
    return std::nullopt;
  }
  auto& stylesheet = components::GetOrCreateStylesheet(unsafeEntityHandle());
  // INVARIANT: The text of the element and the rules both stay in memory, so both count.
  const std::size_t bytes = stylesheet.text.size() + rules.size();
  const std::optional<std::size_t> textBytes =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(bytes, 2);
  if (budget != nullptr &&
      !PreflightStylesheetBudget(*budget, handle_.entity(), bytes, textBytes)) {
    return std::nullopt;
  }

  components::StylesheetComponent changed = stylesheet.withoutContents();
  changed.text = stylesheet.text;
  changed.disabled = stylesheet.disabled;
  changed.replaceRules(rules);
  // INVARIANT: The parser drops the last rules of a sheet that is over a limit. A change must not
  // have that effect on rules that applied before.
  if (changed.stylesheet.securityStats().rejected &&
      !stylesheet.stylesheet.securityStats().rejected) {
    return std::nullopt;
  }
  const std::optional<std::size_t> retainedBytes =
      EstimateStylesheetRetainedBytes(textBytes, changed);
  if (!CanReserveStylesheetBytes(budget, handle_.entity(), retainedBytes)) {
    return std::nullopt;
  }
  if (budget != nullptr) {
    (void)budget->reserve(handle_.entity(), *retainedBytes,
                          components::ParsedPayloadResourceBudget::Category::Stylesheet);
  }
  DocumentMutationBatch mutation = handle_.mutationBatch();
  stylesheet = std::move(changed);
  components::RenderingContext(*handle_.registry()).invalidateRenderTree();
  return stylesheet.contentId();
}

bool SVGStyleElement::visitSelectorIds(const std::function<bool(const SelectorId&)>& visit) const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  const auto* stylesheetComponent = handle_.try_get<components::StylesheetComponent>();
  if (stylesheetComponent == nullptr || !stylesheetComponent->isCssType()) {
    return true;
  }
  const components::SelectorDependencySummary& summary = stylesheetComponent->dependencySummary;
  for (const components::SelectorDependencySummary::Entry& entry : summary.ids()) {
    if (!visit(SelectorId{.id = entry.name})) {
      return false;
    }
  }
  for (const components::SelectorDependencySummary::IdAttributeValue& value :
       summary.idAttributeValues()) {
    if (!visit(SelectorId{.id = value.value, .caseInsensitive = value.caseInsensitive})) {
      return false;
    }
  }
  return true;
}

bool SVGStyleElement::isCssType() const {
  const auto* stylesheetComponent = handle_.try_get<components::StylesheetComponent>();
  if (stylesheetComponent) {
    return stylesheetComponent->isCssType();
  } else {
    // If there is no StylesheetComponent, assume the type attribute is empty, which is by default
    // CSS.
    return true;
  }
}

RcString SVGStyleElement::media() const {
  return getAttribute("media").value_or(RcString());
}

void SVGStyleElement::setMedia(const RcStringOrRef& value) {
  (void)setAttribute("media", value);
}

RcString SVGStyleElement::title() const {
  return getAttribute("title").value_or(RcString());
}

void SVGStyleElement::setTitle(const RcStringOrRef& value) {
  (void)setAttribute("title", value);
}

bool SVGStyleElement::disabled() const {
  [[maybe_unused]] DocumentReadAccess access = handle_.readAccess();
  const auto* stylesheetComponent = handle_.try_get<components::StylesheetComponent>();
  return stylesheetComponent != nullptr && stylesheetComponent->isCssType() &&
         stylesheetComponent->disabled;
}

void SVGStyleElement::setDisabled(bool disabled) {
  DocumentWriteAccess disabledAccess = handle_.writeAccess();
  if (!isCssType() || disabled == this->disabled()) {
    return;
  }
  DocumentMutationBatch mutation = handle_.mutationBatch();
  components::GetOrCreateStylesheet(unsafeEntityHandle()).disabled = disabled;
  components::RenderingContext(*handle_.registry()).invalidateRenderTree();
}

}  // namespace donner::svg
