#include "donner/svg/SVGDocument.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "donner/base/Utils.h"
#include "donner/base/element/ElementTraversalGenerators.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/ElementAttributeApply.h"
#include "donner/svg/ElementAttributeEdit.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/ElementText.h"
#include "donner/svg/FilterAttributes.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGQuerySelector.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/UseReference.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/CurrentView.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/FontResourceGraph.h"
#include "donner/svg/components/HyperlinkComponent.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/ScopedRenderInvalidationRestore.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/TreeMutation.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationStateComponent.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/animation/AnimationTimeline.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/animation/SetAnimationComponent.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/SizedElementComponent.h"
#include "donner/svg/components/layout/SymbolComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/ClipPathComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/paint/StopComponent.h"
#include "donner/svg/components/resources/GifPlayback.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/SelectorContent.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {

namespace {

std::string_view EventTypeName(EventType type) {
  switch (type) {
    case EventType::Click: return "click";
    case EventType::DblClick: return "dblclick";
    case EventType::MouseDown: return "mousedown";
    case EventType::MouseUp: return "mouseup";
    case EventType::MouseMove: return "mousemove";
    case EventType::MouseEnter: return "mouseenter";
    case EventType::MouseLeave: return "mouseleave";
    case EventType::MouseOver: return "mouseover";
    case EventType::MouseOut: return "mouseout";
    case EventType::Wheel: return "wheel";
  }
  return "unknown";
}

SourceRange FallbackRange();

bool CheckedAddProjectionSize(std::size_t& total, std::size_t value) {
  if (value > std::numeric_limits<std::size_t>::max() - total) {
    return false;
  }
  total += value;
  return true;
}

std::optional<std::size_t> ProjectedContentBytes(std::size_t contentBytes, std::size_t chunkCount) {
  return components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(contentBytes,
                                                                                chunkCount);
}

bool IsHrefDataUrl(const xml::XMLNode& node, const xml::XMLQualifiedNameRef& name,
                   std::string_view value) {
  if (name.name != "href") {
    return false;
  }
  if (!name.namespacePrefix.empty() &&
      node.getNamespaceUri(name.namespacePrefix) != xml::components::kXLinkNamespaceUri) {
    return false;
  }
  return components::ParsedPayloadResourceBudget::isDataUrlValue(value);
}

std::optional<std::size_t> AttributePayloadBytes(const xml::XMLNode& node) {
  std::size_t sourceBytes = 0;
  std::size_t opaqueDataBytes = 0;
  std::size_t attributeCount = 0;
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    const std::optional<RcString> value = node.getAttribute(name);
    if (!value.has_value() || !CheckedAddProjectionSize(sourceBytes, name.namespacePrefix.size()) ||
        !CheckedAddProjectionSize(sourceBytes, name.name.size())) {
      return std::nullopt;
    }
    std::size_t& target = IsHrefDataUrl(node, name, *value) ? opaqueDataBytes : sourceBytes;
    if (!CheckedAddProjectionSize(target, value->size())) {
      return std::nullopt;
    }
    ++attributeCount;
  }
  return components::ParsedPayloadResourceBudget::estimateAttributeBytes(
      sourceBytes, opaqueDataBytes, attributeCount);
}

bool FitsCombinedAttributeAndStylePayload(const components::ParsedPayloadResourceBudget& budget,
                                          Entity entity,
                                          std::optional<std::size_t> prospectiveAttrBytes,
                                          std::size_t complexStyleBytes) {
  using Budget = components::ParsedPayloadResourceBudget;
  const std::size_t prevAttr = budget.reservedBytes(entity, Budget::Category::Attribute);
  const std::size_t prevStyle = budget.reservedBytes(entity, Budget::Category::StylePayload);
  const std::size_t retained = budget.securityStats().retainedBytes;
  if (prevAttr > retained || prevStyle > retained - prevAttr) {
    return false;
  }
  const std::size_t retainedWithout = retained - prevAttr - prevStyle;
  const std::size_t newAttr = prospectiveAttrBytes.value_or(prevAttr);
  const std::size_t maxRetained = budget.maximumRetainedBytes();
  if (retainedWithout > maxRetained || newAttr > maxRetained - retainedWithout ||
      complexStyleBytes > maxRetained - retainedWithout - newAttr) {
    return false;
  }
  const std::size_t newTotal = retainedWithout + newAttr + complexStyleBytes;
  if (newTotal <= retained) {
    return true;
  }
  const auto family = budget.familyBudget();
  return family == nullptr ||
         family->canReserve(components::DocumentResourceFamilyBudget::Kind::ParsedPayload,
                            newTotal - retained);
}

std::optional<components::StyleComponent> TryBuildStyleCandidate(const SVGElement& element,
                                                                 std::string_view attrName,
                                                                 std::string_view newValue) {
  if (attrName == "transform") {
    // `transform` is stored in TransformComponent, not StyleComponent; never mutate live state.
    return std::nullopt;
  }
  components::StyleComponent candidate;
  if (const auto* existing = element.entityHandle().try_get<components::StyleComponent>()) {
    candidate = *existing;
  }
  if (attrName == "style") {
    return candidate.setStyle(newValue) ? std::optional(std::move(candidate)) : std::nullopt;
  }
  // Pass an empty EntityHandle so presentation-attribute preflight cannot mutate live components.
  auto res = candidate.trySetPresentationAttribute(EntityHandle(), attrName, newValue);
  return (!res.hasError() && res.result()) ? std::optional(std::move(candidate)) : std::nullopt;
}

std::optional<std::size_t> ProspectiveStylePayloadBytes(const SVGElement& element,
                                                        const xml::XMLQualifiedNameRef& name,
                                                        std::optional<std::string_view> newValue) {
  if (!name.namespacePrefix.empty() || !newValue.has_value()) {
    return std::nullopt;
  }
  if (name.name != "style" && !PropertyRegistry::isPresentationAttributeName(name.name)) {
    return std::nullopt;
  }
  const std::optional<components::StyleComponent> candidate =
      TryBuildStyleCandidate(element, name.name, *newValue);
  if (!candidate.has_value()) {
    return std::nullopt;
  }
  return candidate->complexPropertyBytes();
}

std::optional<ParseDiagnostic> CheckAttributePayloadBudget(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name,
    std::optional<std::string_view> newValue) {
  const std::optional<std::size_t> currentBytes =
      ProspectiveAttributePayloadBytes(element, xml::XMLQualifiedNameRef(""), std::nullopt);
  const std::optional<std::size_t> prospectiveBytes =
      ProspectiveAttributePayloadBytes(element, name, newValue);
  auto& budget =
      element.unsafeEntityHandle().registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const Entity entity = element.unsafeEntityHandle().entity();
  const std::optional<std::size_t> complexStyleBytes =
      ProspectiveStylePayloadBytes(element, name, newValue);
  if (complexStyleBytes.has_value()) {
    const bool combinedFits =
        prospectiveBytes.has_value() &&
        FitsCombinedAttributeAndStylePayload(budget, entity, prospectiveBytes, *complexStyleBytes);
    if (combinedFits) {
      return std::nullopt;
    }
    budget.recordRejection();
    return ParseDiagnostic::Error("Style attribute exceeds the document parsed-payload budget",
                                  FallbackRange());
  }
  const bool attrFits =
      (prospectiveBytes.has_value() && currentBytes.has_value() &&
       *prospectiveBytes <= *currentBytes) ||
      (prospectiveBytes.has_value() &&
       budget.canReserve(entity, *prospectiveBytes,
                         components::ParsedPayloadResourceBudget::Category::Attribute));
  if (!attrFits) {
    budget.recordRejection();
    return ParseDiagnostic::Error("Attributes exceed the document parsed-payload budget",
                                  FallbackRange());
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ReserveProjectedAttributes(EntityHandle handle,
                                                          const xml::XMLNode& node) {
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> bytes = AttributePayloadBytes(node);
  if (bytes.has_value() &&
      budget.reserve(handle.entity(), *bytes,
                     components::ParsedPayloadResourceBudget::Category::Attribute)) {
    return std::nullopt;
  }
  if (!bytes.has_value()) {
    budget.recordRejection();
  }
  return ParseDiagnostic::Error("Attributes exceed the document parsed-payload budget",
                                node.getNodeLocation().value_or(FallbackRange()));
}

std::optional<std::size_t> StylesheetPayloadBytes(std::size_t projectedSourceBytes,
                                                  const css::Stylesheet::SecurityStats& stats,
                                                  std::size_t selectorCacheBytes) {
  return components::ParsedPayloadResourceBudget::estimateStylesheetBytes(
      projectedSourceBytes, stats.componentValues, stats.declarations, stats.rules,
      selectorCacheBytes);
}

void MarkStylesheetChanged(EntityHandle handle);
std::optional<ParseDiagnostic> ProjectStyleContents(
    EntityHandle handle, const xml::XMLNode& node, std::span<const xml::XMLSourceDelta> deltas = {},
    bool* narrowed = nullptr);

bool HasTreeObserver(const Registry& registry) {
  const auto* ctx = registry.ctx().find<donner::components::TreeMutationContext>();
  return ctx != nullptr && ctx->observer != nullptr;
}

std::string_view ObserverSourceText(const Registry& registry) {
  const auto* ctx = registry.ctx().find<donner::components::TreeMutationContext>();
  return (ctx != nullptr && ctx->observer != nullptr) ? ctx->observer->sourceText()
                                                      : std::string_view();
}

/// Whether \p handle is a `<title>`, `<desc>` or `<metadata>` element, whose text only the parser
/// projects.
bool IsDescriptiveElement(EntityHandle handle) {
  const auto* elementType = handle.try_get<components::ElementTypeComponent>();
  if (elementType == nullptr) {
    return false;
  }
  switch (elementType->type()) {
    case ElementType::Title:
    case ElementType::Desc:
    case ElementType::Metadata: return true;
    default: return false;
  }
}

/// Whether \p node is a `<title>`, `<desc>` or `<metadata>` element whose text the parser that
/// built the document can parse again.
bool CanReparseDescriptiveText(const xml::XMLNode& node) {
  const EntityHandle handle = node.entityHandle();
  return handle && IsDescriptiveElement(handle) &&
         static_cast<bool>(handle.registry()
                               ->ctx()
                               .get<components::SVGDocumentContext>()
                               .parseEditedElementContents);
}

std::optional<ParseDiagnostic> ProjectTextContents(EntityHandle handle, const xml::XMLNode& node);

/// Element type of a projected node, and whether this projection just built its SVG element.
struct ProjectedElement {
  ElementType type = ElementType::Unknown;  //!< Retained element type.
  bool builtTypedElement = false;           //!< True for a new or promoted element of a known type.
};

/**
 * Build the SVG element for \p node the way the parser does, or update an existing element's
 * namespace membership.
 *
 * A new node gets the element type its tag names in the SVG namespace, or an unknown element. An
 * existing unknown element is rebuilt in place as that type once its tag names one in the SVG
 * namespace, such as after an `xmlns` edit; its entity and XML node keep their identity. A typed
 * element keeps its type when it leaves the SVG namespace.
 *
 * @param handle Entity of \p node.
 * @param node XML element to project.
 */
ProjectedElement BuildProjectedElement(EntityHandle handle, const xml::XMLNode& node) {
  const xml::XMLQualifiedName tagName(node.tagName());
  const bool isSvgNamespace =
      node.getNamespaceUri(tagName.namespacePrefix) == "http://www.w3.org/2000/svg";
  if (auto* current = handle.try_get<components::ElementTypeComponent>();
      current != nullptr && current->parsedType() != ElementType::Unknown) {
    current->setInSvgNamespace(isSvgNamespace);
    return {.type = current->parsedType()};
  }

  if (isSvgNamespace) {
    ProjectedElement built;
    const bool experimentalElementsEnabled =
        handle.registry()->ctx().get<components::SVGDocumentContext>().experimentalElementsEnabled;
    if (details::ElementFactory::VisitType(
            std::string_view(tagName.name), experimentalElementsEnabled, [&]<typename ElementT>() {
              // Remove the unknown element's own components; the factory adds what its type needs.
              handle.remove<components::ElementTypeComponent, components::TransformComponent,
                            components::RenderingBehaviorComponent>();
              (void)details::ElementFactory::CreateOn<ElementT>(handle);
              built = {.type = ElementT::Type, .builtTypedElement = true};
            })) {
      return built;
    }
  }

  if (!handle.all_of<components::ElementTypeComponent>()) {
    (void)details::ElementFactory::CreateUnknownOn(handle, tagName);
  }
  handle.get<components::ElementTypeComponent>().setInSvgNamespace(isSvgNamespace);
  return {.type = ElementType::Unknown};
}

ProjectedElement EnsureProjectedElementComponents(EntityHandle handle, const xml::XMLNode& node) {
  const ProjectedElement projected = BuildProjectedElement(handle, node);
  if (projected.type == ElementType::Style) {
    // The parser creates the stylesheet when it parses the contents; style projection updates it.
    [[maybe_unused]] auto& stylesheet = components::GetOrCreateStylesheet(handle);
  }
  return projected;
}

SourceRange AttributeRange(std::string_view source, const xml::XMLNode& node,
                           const xml::XMLQualifiedNameRef& name) {
  return node.getAttributeLocation(source, name)
      .value_or(node.getNodeLocation().value_or(
          SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)}));
}

components::RenderTreeState& GetRenderTreeState(EntityHandle handle) {
  Registry& registry = *handle.registry();
  if (!registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().emplace<components::RenderTreeState>();
  }
  return registry.ctx().get<components::RenderTreeState>();
}

void MarkStylesheetChanged(EntityHandle handle) {
  components::RenderTreeState& renderState = GetRenderTreeState(handle);
  renderState.needsFullRebuild = true;
  renderState.requestFullStyleRecompute();
}

bool PrecedesRootElement(const xml::XMLNode& documentNode, Entity piEntity, Entity rootSvgEntity) {
  for (auto sibling = documentNode.firstChild(); sibling; sibling = sibling->nextSibling()) {
    if (sibling->entityHandle().entity() == piEntity) {
      return true;
    }
    if (sibling->entityHandle().entity() == rootSvgEntity ||
        sibling->type() == xml::XMLNode::Type::Element) {
      return false;
    }
  }
  return false;
}

bool IsPrologXmlStylesheetNode(const xml::XMLNode& node, Entity rootSvgEntity) {
  if (node.type() != xml::XMLNode::Type::ProcessingInstruction ||
      node.tagName().name != "xml-stylesheet") {
    return false;
  }
  const EntityHandle handle = node.entityHandle();
  const auto* tree = handle.try_get<donner::components::TreeComponent>();
  if (tree == nullptr || tree->parent() == entt::null) {
    return false;
  }
  const auto parentNode = xml::XMLNode::TryCast(EntityHandle(*handle.registry(), tree->parent()));
  if (!parentNode.has_value() || parentNode->type() != xml::XMLNode::Type::Document) {
    return false;
  }
  return PrecedesRootElement(*parentNode, handle.entity(), rootSvgEntity);
}

void RemoveLinkedStylesheet(EntityHandle handle, EntityHandle rootSvgHandle) {
  if (!handle.valid()) {
    return;
  }
  if (const auto* existing = handle.try_get<components::StylesheetComponent>();
      existing != nullptr && existing->isDocumentLinkedStylesheet) {
    handle.remove<components::StylesheetComponent>();
    components::StyleSystem::discardComputedStyles(*handle.registry());
    MarkStylesheetChanged(rootSvgHandle);
  }
}

void SyncPrologXmlStylesheet(const xml::XMLNode& node, EntityHandle rootSvgHandle) {
  const EntityHandle handle = node.entityHandle();
  if (!handle.valid()) {
    return;
  }
  if (!IsPrologXmlStylesheetNode(node, rootSvgHandle.entity())) {
    RemoveLinkedStylesheet(handle, rootSvgHandle);
    return;
  }
  const std::optional<components::ExternalStylesheetSpec> spec =
      components::ParseXmlStylesheetPseudoAttributes(node.value().value_or(RcString()));
  if (!spec) {
    RemoveLinkedStylesheet(handle, rootSvgHandle);
    return;
  }
  components::AttachExternalStylesheet(handle, *spec,
                                       node.sourceStartOffset().value_or(FileOffset::Offset(0)));
  components::StyleSystem::discardComputedStyles(*handle.registry());
  MarkStylesheetChanged(rootSvgHandle);
}

void SyncDocumentPrologXmlStylesheets(const xml::XMLNode& documentNode,
                                      EntityHandle rootSvgHandle) {
  Registry& registry = *rootSvgHandle.registry();
  std::vector<Entity> staleLinked;
  for (auto view = registry.view<components::StylesheetComponent>(); const Entity entity : view) {
    const auto& sheet = view.get<components::StylesheetComponent>(entity);
    if (!sheet.isDocumentLinkedStylesheet ||
        registry.all_of<components::ElementTypeComponent>(entity)) {
      continue;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
    if (!node.has_value() || !IsPrologXmlStylesheetNode(*node, rootSvgHandle.entity())) {
      staleLinked.push_back(entity);
    }
  }
  for (const Entity entity : staleLinked) {
    RemoveLinkedStylesheet(EntityHandle(registry, entity), rootSvgHandle);
  }
  for (auto child = documentNode.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::ProcessingInstruction) {
      SyncPrologXmlStylesheet(*child, rootSvgHandle);
    }
  }
}

void MarkSubtreeReplaced(EntityHandle handle) {
  components::RenderTreeState& renderState = GetRenderTreeState(handle);
  renderState.needsFullRebuild = true;
  renderState.requestFullStyleRecompute();

  if (handle.all_of<components::ElementTypeComponent>()) {
    handle.get_or_emplace<components::DirtyFlagsComponent>().mark(
        components::DirtyFlagsComponent::All);
  }

  donner::components::ForAllChildrenRecursive(handle, [&](EntityHandle descendant) {
    if (descendant.entity() != handle.entity() &&
        descendant.all_of<components::ElementTypeComponent>()) {
      descendant.get_or_emplace<components::DirtyFlagsComponent>().mark(
          components::DirtyFlagsComponent::All);
    }
  });
}

void MarkChildRemoved(EntityHandle parentHandle) {
  components::RenderTreeState& renderState = GetRenderTreeState(parentHandle);
  renderState.needsFullRebuild = true;
  // Removing a child changes structural selector matches (:nth-child, :empty, :first-child and
  // the sibling combinators) for the elements that remain. Per-entity dirty flags do not track
  // those non-local dependencies, so the whole tree has to be restyled.
  renderState.requestFullStyleRecompute();

  parentHandle.get_or_emplace<components::DirtyFlagsComponent>().mark(
      components::DirtyFlagsComponent::All);
}

void MarkDirtySubtree(EntityHandle handle, uint16_t flags) {
  handle.get_or_emplace<components::DirtyFlagsComponent>().mark(flags);

  donner::components::ForAllChildrenRecursive(handle, [flags](EntityHandle descendant) {
    descendant.get_or_emplace<components::DirtyFlagsComponent>().mark(flags);
  });
}

void MarkChildInserted(EntityHandle parentHandle, EntityHandle childHandle) {
  components::RenderTreeState& renderState = GetRenderTreeState(parentHandle);
  renderState.needsFullRebuild = true;
  renderState.requestFullStyleRecompute();

  parentHandle.get_or_emplace<components::DirtyFlagsComponent>().mark(
      components::DirtyFlagsComponent::All);
  MarkDirtySubtree(childHandle, components::DirtyFlagsComponent::All);
}

SourceRange FallbackRange() {
  return SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)};
}

xml::XMLNode EnsureXMLSubtreeForSVGElement(xml::XMLDocument& document, const SVGElement& element) {
  std::optional<xml::XMLNode> rootNode;
  std::vector<std::pair<SVGElement, bool>> stack{{element, true}};
  while (!stack.empty()) {
    auto [current, isRoot] = stack.back();
    stack.pop_back();
    const EntityHandle handle = current.unsafeEntityHandle();
    std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(handle);
    const bool createMissingDescendants = !node.has_value();
    if (!node.has_value()) {
      node = xml::XMLNode::CreateElementNodeOn(document, handle, current.tagName());
    }
    if (isRoot) {
      rootNode = *node;
    }
    for (std::optional<SVGElement> child = current.firstChild(); child.has_value();
         child = child->nextSibling()) {
      if (createMissingDescendants ||
          xml::XMLNode::TryCast(child->unsafeEntityHandle()).has_value()) {
        stack.emplace_back(*child, false);
      }
    }
  }
  return *rootNode;
}

void ResetOverLimitTextComponent(EntityHandle handle, const xml::XMLNode& node) {
  auto& text = handle.get<components::TextComponent>();
  text.text = RcString();
  text.textChunks.clear();
  text.textChunks.emplace_back();
  for (std::optional<xml::XMLNode> child = node.firstChild(); child; child = child->nextSibling()) {
    child->entityHandle().remove<components::TextChunkPositionComponent>();
  }
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  (void)budget.reserve(handle.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::ProjectedText);
  (void)components::InvalidateTextLayout(handle);
}

std::optional<ParseDiagnostic> ProjectTextContents(EntityHandle handle, const xml::XMLNode& node) {
  if (!handle.all_of<components::TextComponent>()) {
    return std::nullopt;
  }

  std::size_t contentBytes = 0;
  std::size_t chunkCount = 0;
  const std::size_t maximumChunks =
      handle.registry()->ctx().get<components::SVGDocumentContext>().maximumContentProjectionChunks;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      ++chunkCount;
      if (const auto value = child->value();
          value && !CheckedAddProjectionSize(contentBytes, value->size())) {
        ResetOverLimitTextComponent(handle, node);
        return ParseDiagnostic::Error("Text content size overflow",
                                      node.getNodeLocation().value_or(FallbackRange()));
      }
    } else if (child->type() == xml::XMLNode::Type::Element) {
      ++chunkCount;
    }
    if (chunkCount > maximumChunks) {
      ResetOverLimitTextComponent(handle, node);
      return ParseDiagnostic::Error("Text content has too many chunks",
                                    node.getNodeLocation().value_or(FallbackRange()));
    }
  }

  const std::optional<std::size_t> projectedBytes = ProjectedContentBytes(contentBytes, chunkCount);
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  if (!projectedBytes.has_value() ||
      !budget.reserve(handle.entity(), *projectedBytes,
                      components::ParsedPayloadResourceBudget::Category::ProjectedText)) {
    if (!projectedBytes.has_value()) {
      budget.recordRejection();
    }
    ResetOverLimitTextComponent(handle, node);
    return ParseDiagnostic::Error("Text content exceeds the document parsed-payload budget",
                                  node.getNodeLocation().value_or(FallbackRange()));
  }

  auto& text = handle.get<components::TextComponent>();
  components::ProjectDirectText(text, node, contentBytes);
  if (text.textChunks.empty()) {
    text.textChunks.emplace_back();
  }
  (void)components::InvalidateTextLayout(handle);
  return std::nullopt;
}

std::optional<std::size_t> MapContiguousStyleEdit(const components::StylesheetSourceMap& map,
                                                  std::size_t documentOffset, std::size_t length) {
  for (const auto& segment : map.segments()) {
    if (!segment.documentStartOffset.offset ||
        documentOffset < *segment.documentStartOffset.offset) {
      continue;
    }
    const std::size_t relative = documentOffset - *segment.documentStartOffset.offset;
    const std::size_t segmentLength = segment.cssEndOffset - segment.cssStartOffset;
    if (relative <= segmentLength && length <= segmentLength - relative) {
      return segment.cssStartOffset + relative;
    }
  }
  return std::nullopt;
}

bool ProjectIncrementalStyleEdit(components::StylesheetComponent& projected,
                                 const components::StylesheetComponent& previous,
                                 std::string_view combined,
                                 const components::StylesheetSourceMap& sourceMap,
                                 std::span<const xml::XMLSourceDelta> deltas,
                                 css::EditedRuleWindow* changed) {
  if (deltas.size() != 1) {
    return false;
  }
  const auto& delta = deltas.front();
  const auto before = MapContiguousStyleEdit(previous.sourceMap, delta.offset, delta.removedLength);
  const auto after = MapContiguousStyleEdit(sourceMap, delta.offset, delta.insertedLength);
  if (!before || before != after) {
    return false;
  }
  const std::string_view oldText(previous.text);
  if (*before > oldText.size() || *after > combined.size() ||
      oldText.substr(*before, delta.removedLength).find('&') != std::string_view::npos ||
      combined.substr(*after, delta.insertedLength).find('&') != std::string_view::npos) {
    return false;
  }
  return projected.applyTextEdit(previous, combined, sourceMap, *before, delta.removedLength,
                                 delta.insertedLength, changed);
}

struct ProjectedStyleSize {
  std::size_t bytes;
  std::size_t chunks;
};

ParseResult<ProjectedStyleSize> FallbackDirectStyleSize(const xml::XMLNode& node,
                                                        std::size_t maximumChunks) {
  ProjectedStyleSize size{0, 0};
  if (const std::optional<RcString> value = node.value(); value.has_value()) {
    size = ProjectedStyleSize{value->size(), value->empty() ? std::size_t{0} : std::size_t{1}};
  }
  if (size.chunks > maximumChunks) {
    return ParseDiagnostic::Error("Stylesheet has too many content chunks",
                                  node.getNodeLocation().value_or(FallbackRange()));
  }
  return size;
}

ParseResult<ProjectedStyleSize> CountStyleProjection(const xml::XMLNode& node,
                                                     std::size_t maximumChunks) {
  std::size_t contentBytes = 0;
  std::size_t chunkCount = 0;
  bool foundContentChild = false;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::Data && child->type() != xml::XMLNode::Type::CData) {
      continue;
    }
    foundContentChild = true;
    ++chunkCount;
    if (const auto value = child->value();
        value && !CheckedAddProjectionSize(contentBytes, value->size())) {
      return ParseDiagnostic::Error("Stylesheet content size overflow", FileOffset::Offset(0));
    }
    if (chunkCount > maximumChunks) {
      return ParseDiagnostic::Error("Stylesheet has too many content chunks",
                                    FileOffset::Offset(0));
    }
  }
  return foundContentChild
             ? ParseResult<ProjectedStyleSize>(ProjectedStyleSize{contentBytes, chunkCount})
             : FallbackDirectStyleSize(node, maximumChunks);
}

struct ProjectedStyleContents {
  std::string text;
  components::StylesheetSourceMap map;
  /// Estimated size of the text and its chunks in memory.
  std::size_t sourceBytes = 0;
};

ParseDiagnostic StylesheetBudgetError(const xml::XMLNode& node) {
  return ParseDiagnostic::Error("Stylesheet exceeds the document parsed-payload budget",
                                node.getNodeLocation().value_or(FallbackRange()));
}

void AddProjectedSourceSegment(components::StylesheetSourceMap& sourceMap,
                               const std::optional<SourceRange>& location, std::size_t cssStart,
                               std::size_t length) {
  if (location && location->start.offset && location->end.offset &&
      *location->end.offset >= *location->start.offset &&
      *location->end.offset - *location->start.offset == length) {
    sourceMap.addSegment(cssStart, cssStart + length, location->start);
  }
}

ParseResult<ProjectedStyleContents> ReadStyleProjection(const xml::XMLNode& node,
                                                        std::size_t contentBytes) {
  std::string combined;
  combined.reserve(contentBytes);
  components::StylesheetSourceMap sourceMap;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      if (std::optional<RcString> value = child->value()) {
        const std::size_t cssStartOffset = combined.size();
        combined += *value;
        std::optional<SourceRange> childValueLocation = child->getValueLocation();
        if (!childValueLocation.has_value() && child->type() == xml::XMLNode::Type::Data) {
          childValueLocation = child->getNodeLocation();
        }

        AddProjectedSourceSegment(sourceMap, childValueLocation, cssStartOffset, value->size());
      }
    } else if (child->type() == xml::XMLNode::Type::Comment) {
      continue;
    } else {
      return ParseDiagnostic::Error(
          "Unexpected <style> element contents",
          child->getNodeLocation().value_or(node.getNodeLocation().value_or(
              SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)})));
    }
  }

  sourceMap.setCssLength(combined.size());

  return ProjectedStyleContents{std::move(combined), std::move(sourceMap)};
}

std::optional<css::EditedRuleWindow> ParseProjectedStylesheet(
    components::StylesheetComponent& projected, const components::StylesheetComponent& previous,
    ProjectedStyleContents contents, std::span<const xml::XMLSourceDelta> deltas) {
  css::EditedRuleWindow changed{};
  if (ProjectIncrementalStyleEdit(projected, previous, contents.text, contents.map, deltas,
                                  &changed)) {
    projected.importGeneration = previous.importGeneration;
    return changed;
  }
  projected.parseStylesheet(std::string_view(contents.text), std::move(contents.map));
  return std::nullopt;
}

/**
 * Borrow the authored bytes of one parsed rule.
 * @param sheet Owning stylesheet. The returned view aliases `sheet.text` and remains valid only
 *   while that storage is alive and unchanged.
 * @param rule Rule whose local source range is mapped into the stylesheet text.
 * @return Borrowed rule bytes, or an empty view when the retained range is invalid.
 */
std::string_view RuleSourceText(const components::StylesheetComponent& sheet UTILS_LIFETIME_BOUND,
                                const css::SelectorRule& rule) {
  const std::string_view source(sheet.text);
  const auto start = rule.ruleSourceRange.start.offset;
  const auto end = rule.ruleSourceRange.end.offset;
  if (!start || !end || *end <= *start || *end > source.size()) {
    return {};
  }
  return source.substr(*start, *end - *start);
}

bool RuleRetainsSource(const css::SelectorRule& rule) {
  return std::ranges::any_of(rule.declarations, [](const auto& declaration) {
    const std::string_view name(declaration.name);
    return name.starts_with("--") ||
           declaration.variableReferences != css::VariableReferences::None ||
           PropertyRegistry::retainsDeclarationSource(name);
  });
}

/**
 * Trim text-identical rules from both ends of an edited rule window.
 * @param previous Owner of the first returned span.
 * @param projected Owner of the second returned span.
 * @param edit Old and new rule ranges produced by incremental stylesheet parsing.
 * @return Borrowed changed-rule spans. The first remains valid only while
 *   `previous.stylesheet` is alive and unchanged. The second remains valid only while
 *   `projected.stylesheet` is alive and unchanged.
 */
std::pair<std::span<const css::SelectorRule>, std::span<const css::SelectorRule>>
TrimUnchangedWindowRules(const components::StylesheetComponent& previous UTILS_LIFETIME_BOUND,
                         const components::StylesheetComponent& projected UTILS_LIFETIME_BOUND,
                         const css::EditedRuleWindow& edit) {
  auto removed = previous.stylesheet.rules().subspan(edit.oldBegin, edit.oldCount);
  auto added = projected.stylesheet.rules().subspan(edit.newBegin, edit.newCount);
  const auto sameText = [&](const css::SelectorRule& oldRule, const css::SelectorRule& newRule) {
    const auto oldText = RuleSourceText(previous, oldRule);
    return !oldText.empty() && oldText == RuleSourceText(projected, newRule) &&
           (oldRule.ruleSourceRange.start == newRule.ruleSourceRange.start ||
            !RuleRetainsSource(oldRule));
  };
  while (!removed.empty() && !added.empty() && sameText(removed.front(), added.front())) {
    removed = removed.subspan(1);
    added = added.subspan(1);
  }
  while (!removed.empty() && !added.empty() && sameText(removed.back(), added.back())) {
    removed = removed.first(removed.size() - 1);
    added = added.first(added.size() - 1);
  }
  return {removed, added};
}

bool TryNarrowStylesheetEdit(Registry& registry, const components::StylesheetComponent& previous,
                             const components::StylesheetComponent& projected,
                             const css::EditedRuleWindow& edit) {
  if (previous.dependencySummary.usesHas() || projected.dependencySummary.usesHas()) {
    return false;
  }
  // Retained deferred declarations can embed offsets into the original stylesheet.
  const auto oldRules = previous.stylesheet.rules();
  if (previous.text.size() != projected.text.size() &&
      std::ranges::any_of(oldRules.subspan(edit.oldBegin + edit.oldCount), RuleRetainsSource)) {
    return false;
  }
  const auto [removed, added] = TrimUnchangedWindowRules(previous, projected, edit);
  return components::StyleSystem::invalidateStylesheetRules(registry, removed, added,
                                                            components::ApplyLiveStyleUpdate);
}

/// The stylesheet of \p handle if its contents are CSS. The stylesheet of a `<style>` with another
/// type holds no contents, so its bytes are released.
components::StylesheetComponent* FindCssStylesheet(EntityHandle handle) {
  if (!handle.all_of<components::ElementTypeComponent>() ||
      handle.get<components::ElementTypeComponent>().type() != ElementType::Style) {
    return nullptr;
  }

  auto* stylesheet = handle.try_get<components::StylesheetComponent>();
  if (stylesheet != nullptr && !stylesheet->isCssType()) {
    return nullptr;
  }
  return stylesheet;
}

/// Read the CSS text of \p node, if parsing it fits the limits of the document.
ParseResult<ProjectedStyleContents> ReadStyleWithinLimits(EntityHandle handle,
                                                          const xml::XMLNode& node) {
  auto& context = handle.registry()->ctx();
  auto& budget = context.get<components::ParsedPayloadResourceBudget>();
  const auto counts = CountStyleProjection(
      node, context.get<components::SVGDocumentContext>().maximumContentProjectionChunks);
  if (counts.hasError()) {
    (void)budget.reserve(handle.entity(), 0,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet);
    return counts.error();
  }
  const auto [contentBytes, chunkCount] = counts.result();
  const std::optional<std::size_t> projectedSourceBytes =
      ProjectedContentBytes(contentBytes, chunkCount);
  if (!projectedSourceBytes.has_value() ||
      !budget.reserve(handle.entity(), *projectedSourceBytes,
                      components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    if (!projectedSourceBytes.has_value()) {
      budget.recordRejection();
    }
    (void)budget.reserve(handle.entity(), 0,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet);
    return StylesheetBudgetError(node);
  }
  const std::optional<std::size_t> preflightBytes =
      components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(
          contentBytes, *projectedSourceBytes);
  if (!preflightBytes.has_value() ||
      !budget.canReserve(handle.entity(), *preflightBytes,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget.recordRejection();
    return StylesheetBudgetError(node);
  }

  auto contents = ReadStyleProjection(node, contentBytes);
  if (contents.hasResult()) {
    contents.result().sourceBytes = *projectedSourceBytes;
  }
  return contents;
}

/// Reserve the bytes that \p projected, parsed from \p sourceBytes of \p node, keeps in memory.
/// They replace the bytes that \p handle had reserved for its stylesheet.
std::optional<ParseDiagnostic> ReserveStylesheet(EntityHandle handle, const xml::XMLNode& node,
                                                 std::size_t sourceBytes,
                                                 const components::StylesheetComponent& projected) {
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> retainedBytes = StylesheetPayloadBytes(
      sourceBytes, projected.stylesheet.securityStats(), projected.selectorCacheBytes());
  if (!retainedBytes.has_value()) {
    budget.recordRejection();
    return StylesheetBudgetError(node);
  }
  if (!budget.reserve(handle.entity(), *retainedBytes,
                      components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    return StylesheetBudgetError(node);
  }
  return std::nullopt;
}

/// Update raw text on a non-CSS `<style>` element without parsing it as CSS.
std::optional<ParseDiagnostic> SyncNonCssStylesheet(EntityHandle handle, const xml::XMLNode& node,
                                                    components::StylesheetComponent& stylesheet) {
  std::string rawText;
  std::size_t chunkCount = 0;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      ++chunkCount;
      if (const std::optional<RcString> value = child->value()) {
        rawText.append(value->data(), value->size());
      }
    }
  }
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  if (rawText.empty()) {
    stylesheet = stylesheet.withoutContents();
    (void)budget.reserve(handle.entity(), 0,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet);
    return std::nullopt;
  }
  const std::optional<std::size_t> bytes =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(rawText.size(),
                                                                             chunkCount);
  if (!bytes.has_value() ||
      !budget.reserve(handle.entity(), *bytes,
                      components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    if (!bytes.has_value()) {
      budget.recordRejection();
    }
    return StylesheetBudgetError(node);
  }
  stylesheet = stylesheet.withoutContents();
  stylesheet.text = RcString(rawText);
  return std::nullopt;
}

std::optional<ParseDiagnostic> MaybeSyncNonCssStylesheet(EntityHandle handle,
                                                         const xml::XMLNode& node) {
  const auto* elementType = handle.try_get<components::ElementTypeComponent>();
  if (elementType == nullptr || elementType->type() != ElementType::Style) {
    return std::nullopt;
  }
  if (auto* nonCss = handle.try_get<components::StylesheetComponent>();
      nonCss != nullptr && !nonCss->isCssType()) {
    return SyncNonCssStylesheet(handle, node, *nonCss);
  }
  return std::nullopt;
}

void ResetOverLimitStyleComponent(EntityHandle handle,
                                  components::StylesheetComponent& stylesheet) {
  stylesheet = stylesheet.withoutContents();
  MarkStylesheetChanged(handle);
}

/// Apply a source edit to the stylesheet of \p handle. Only the edited rules are parsed again if
/// \p deltas allow it.
std::optional<ParseDiagnostic> ProjectStyleContents(EntityHandle handle, const xml::XMLNode& node,
                                                    std::span<const xml::XMLSourceDelta> deltas,
                                                    bool* narrowed) {
  components::StylesheetComponent* stylesheet = FindCssStylesheet(handle);
  if (stylesheet == nullptr) {
    return MaybeSyncNonCssStylesheet(handle, node);
  }
  auto contents = ReadStyleWithinLimits(handle, node);
  if (contents.hasError()) {
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return contents.error();
  }

  const std::size_t sourceBytes = contents.result().sourceBytes;
  components::StylesheetComponent projected = stylesheet->withoutContents();
  const auto changed =
      ParseProjectedStylesheet(projected, *stylesheet, std::move(contents.result()), deltas);
  // An edit elsewhere, such as a namespace declaration on an ancestor, can bring the same text
  // here.
  projected.disabled = stylesheet->disabled && projected.text == stylesheet->text;
  if (auto diagnostic = ReserveStylesheet(handle, node, sourceBytes, projected)) {
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return diagnostic;
  }
  // An edit enables a disabled stylesheet, which brings back every rule and not only the edited
  // ones.
  if (narrowed && changed && stylesheet->isActive() == projected.isActive()) {
    *narrowed = TryNarrowStylesheetEdit(*handle.registry(), *stylesheet, projected, *changed);
  }
  *stylesheet = std::move(projected);
  return std::nullopt;
}

/// Parse the whole stylesheet of \p handle, an element that was just built. Programs that never
/// edit the source also link this function, so it must not use the code that updates a stylesheet
/// after an edit.
std::optional<ParseDiagnostic> ParseNewStyleContents(EntityHandle handle,
                                                     const xml::XMLNode& node) {
  components::StylesheetComponent* stylesheet = FindCssStylesheet(handle);
  if (stylesheet == nullptr) {
    return MaybeSyncNonCssStylesheet(handle, node);
  }
  auto contents = ReadStyleWithinLimits(handle, node);
  if (contents.hasError()) {
    (void)handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>().reserve(
        handle.entity(), 0, components::ParsedPayloadResourceBudget::Category::Stylesheet);
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return contents.error();
  }

  components::StylesheetComponent projected = stylesheet->withoutContents();
  projected.parseStylesheet(std::string_view(contents.result().text),
                            std::move(contents.result().map));
  projected.disabled = stylesheet->disabled && projected.text == stylesheet->text;
  if (auto diagnostic = ReserveStylesheet(handle, node, contents.result().sourceBytes, projected)) {
    (void)handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>().reserve(
        handle.entity(), 0, components::ParsedPayloadResourceBudget::Category::Stylesheet);
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return diagnostic;
  }
  *stylesheet = std::move(projected);
  return std::nullopt;
}

/// Keeps the removed nodes of a document while it exists.
struct RetainedNodes {
  explicit RetainedNodes(SVGDocumentHandle documentState)
      : state(std::move(documentState)), deferral(*state) {}

  SVGDocumentHandle state;
  DetachedNodeCollectionDeferral deferral;
};

void FreeRemovedNodes(DocumentState& state) {
  // This never waits. If another thread uses the document now, a later edit frees the nodes.
  if (const std::optional<DocumentWriteAccess> access = state.tryWrite()) {
    if (!state.detachedNodeState().detachedRoots.empty()) {
      components::NodeLifetimeCollector::Collect(state.registry());
    } else {
      components::NodeLifetimeCollector::CollectPutOff(state.registry());
    }
  }
}

struct SvgWriteBatch {
  SVGDocumentHandle state;
  std::optional<DocumentMutationBatch> batch;
  DetachedNodeCollectionDeferral deferral;

  explicit SvgWriteBatch(SVGDocumentHandle documentState)
      : state(std::move(documentState)), deferral(*state) {
    batch.emplace(*state);
  }
};

using SetAttributeFromMutationFn = void (*)(EntityHandle, const xml::XMLQualifiedNameRef&,
                                            std::string_view, bool*, bool);
using AttributeFromMutationFn = void (*)(EntityHandle, const xml::XMLQualifiedNameRef&);

bool IsNamespaceDeclaration(const xml::XMLQualifiedNameRef& name) {
  return name.namespacePrefix == "xmlns" || name == xml::XMLQualifiedNameRef("xmlns");
}

bool HasPrefixedHrefAttribute(const donner::components::AttributesComponent& attributes,
                              std::string_view prefix) {
  return attributes.hasAttribute(xml::XMLQualifiedNameRef(RcString(prefix), "href"));
}

std::optional<RcString> EffectiveHrefAttribute(
    EntityHandle handle, const donner::components::AttributesComponent& attributes) {
  if (auto plain = attributes.getAttribute(xml::XMLQualifiedNameRef("href"))) {
    return plain;
  }
  return xml::components::FindXLinkAttribute(*handle.registry(), handle.entity(), attributes,
                                             "href");
}

void ReconcileImageComponentHref(EntityHandle handle, const std::optional<RcString>& href,
                                 bool removeWhenEmpty) {
  const auto* existing = handle.try_get<components::ImageComponent>();
  const RcString nextHref = href.value_or(RcString());
  const RcString prevHref = existing ? existing->href : RcString();
  if (removeWhenEmpty && nextHref.empty()) {
    if (existing) {
      handle.remove<components::ImageComponent, components::LoadedImageComponent,
                    components::LoadedSVGImageComponent>();
      components::LayoutSystem().invalidate(handle);
    }
    return;
  }
  if (!existing && nextHref.empty()) {
    return;
  }
  if (!existing || prevHref != nextHref) {
    handle.get_or_emplace<components::ImageComponent>().href = nextHref;
    handle.remove<components::LoadedImageComponent, components::LoadedSVGImageComponent>();
    components::LayoutSystem().invalidate(handle);
  }
}

void ReconcilePaintOrFilterHref(EntityHandle handle, ElementType type,
                                const std::optional<RcString>& nonEmptyHref) {
  if (type == ElementType::LinearGradient || type == ElementType::RadialGradient) {
    if (auto* gradient = handle.try_get<components::GradientComponent>()) {
      gradient->href = nonEmptyHref;
      components::ShadowTreeSystem().teardownInstances(handle);
      handle.remove<components::ComputedShadowTreeComponent>();
    }
    return;
  }
  if (type == ElementType::Filter) {
    if (auto* filter = handle.try_get<components::FilterComponent>()) {
      filter->href =
          nonEmptyHref ? std::optional<Reference>(Reference(*nonEmptyHref)) : std::nullopt;
      details::InvalidateComputedFilters(ElementAnchor(handle));
    }
    return;
  }
  if (type == ElementType::Pattern) {
    if (auto* pattern = handle.try_get<components::PatternComponent>()) {
      pattern->href = nonEmptyHref;
      components::ShadowTreeSystem().teardownInstances(handle);
      handle.remove<components::ComputedShadowTreeComponent>();
    }
  }
}

void ReconcileLinkOrTextHref(EntityHandle handle, ElementType type,
                             const std::optional<RcString>& href,
                             const std::optional<RcString>& nonEmptyHref) {
  if (type == ElementType::A) {
    if (auto* link = handle.try_get<components::HyperlinkComponent>()) {
      link->href = href.value_or(RcString());
    }
    return;
  }
  if (type == ElementType::TextPath) {
    if (auto* textPath = handle.try_get<components::TextPathComponent>()) {
      textPath->href = href.value_or(RcString());
      components::InvalidateTextLayout(handle);
    }
    return;
  }
  if (type == ElementType::MPath) {
    if (auto* mpath = handle.try_get<components::MPathComponent>()) {
      mpath->href = nonEmptyHref ? std::string(*nonEmptyHref) : std::string();
    }
  }
}

void ReconcileElementNamespaceHref(EntityHandle handle, std::string_view prefix) {
  const auto* type = handle.try_get<components::ElementTypeComponent>();
  const auto* attributes = handle.try_get<donner::components::AttributesComponent>();
  if (!type || !attributes || !HasPrefixedHrefAttribute(*attributes, prefix)) {
    return;
  }
  const std::optional<RcString> href = EffectiveHrefAttribute(handle, *attributes);
  const std::optional<RcString> nonEmptyHref = (href && !href->empty()) ? href : std::nullopt;
  const ElementType elementType = type->type();
  if (elementType == ElementType::Image) {
    ReconcileImageComponentHref(handle, href, /*removeWhenEmpty=*/false);
    return;
  }
  if (elementType == ElementType::FeImage) {
    if (auto* feImage = handle.try_get<components::FEImageComponent>()) {
      feImage->href = href.value_or(RcString());
    }
    ReconcileImageComponentHref(handle, href, /*removeWhenEmpty=*/true);
    details::InvalidateComputedFilters(ElementAnchor(handle));
    return;
  }
  if (elementType == ElementType::Use) {
    RetargetUseFromAttributes(handle);
    return;
  }
  ReconcilePaintOrFilterHref(handle, elementType, nonEmptyHref);
  ReconcileLinkOrTextHref(handle, elementType, href, nonEmptyHref);
}

void ReconcileSubtreeNamespaceHrefs(const xml::XMLNode& node, std::string_view prefix) {
  if (prefix.empty() || node.type() != xml::XMLNode::Type::Element) {
    return;
  }
  ReconcileElementNamespaceHref(node.entityHandle(), prefix);
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    ReconcileSubtreeNamespaceHrefs(*child, prefix);
  }
}

void UpdateNamespaceMembership(const xml::XMLNode& node) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return;
  }
  if (auto* type = node.entityHandle().try_get<components::ElementTypeComponent>()) {
    const xml::XMLQualifiedName name(node.tagName());
    type->setInSvgNamespace(node.getNamespaceUri(name.namespacePrefix) ==
                            "http://www.w3.org/2000/svg");
  }
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    UpdateNamespaceMembership(*child);
  }
}

using ReconcileNamespaceFn = void (*)(SVGDocumentHandle, EntityHandle,
                                      const xml::XMLQualifiedNameRef&);

void RecordModelHookDiagnostic(Registry& registry, ParseDiagnostic diagnostic) {
  if (auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
      docCtx != nullptr && !docCtx->lastModelHookDiagnostic.has_value()) {
    docCtx->lastModelHookDiagnostic = std::move(diagnostic);
  }
}

bool SyncAttributeBudgetForEntity(EntityHandle handle, bool recordDiagnostic = true) {
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const auto* attrs = handle.try_get<donner::components::AttributesComponent>();
  if (attrs == nullptr) {
    (void)budget.reserve(handle.entity(), 0,
                         components::ParsedPayloadResourceBudget::Category::Attribute);
    return true;
  }
  std::size_t sourceBytes = 0;
  std::size_t count = 0;
  for (const xml::XMLQualifiedNameRef& attrName : attrs->attributes()) {
    if (const std::optional<RcString> val = attrs->getAttribute(attrName)) {
      sourceBytes += attrName.namespacePrefix.size() + attrName.name.size() + val->size();
      ++count;
    }
  }
  const std::optional<std::size_t> bytes =
      components::ParsedPayloadResourceBudget::estimateAttributeBytes(sourceBytes, count);
  if (bytes.has_value() &&
      budget.reserve(handle.entity(), *bytes,
                     components::ParsedPayloadResourceBudget::Category::Attribute)) {
    return true;
  }
  if (!bytes.has_value()) {
    budget.recordRejection();
  }
  (void)budget.reserve(handle.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::Attribute);
  if (recordDiagnostic) {
    RecordModelHookDiagnostic(
        *handle.registry(),
        ParseDiagnostic::Error("Attribute payload exceeds the document parsed-payload budget",
                               FallbackRange()));
  }
  return false;
}

void ClearTypedAttributesForOverBudgetEntity(EntityHandle handle,
                                             AttributeFromMutationFn removeAttributeFromMutation,
                                             AttributeFromMutationFn applyTypedAttribute) {
  const auto* attrs = handle.try_get<donner::components::AttributesComponent>();
  if (attrs == nullptr) {
    return;
  }
  std::vector<std::pair<xml::XMLQualifiedName, RcString>> saved;
  for (const xml::XMLQualifiedNameRef& attrName : attrs->attributes()) {
    if (const std::optional<RcString> val = attrs->getAttribute(attrName)) {
      saved.emplace_back(
          xml::XMLQualifiedName(RcString(attrName.namespacePrefix), RcString(attrName.name)), *val);
    }
  }
  for (const auto& [attrName, val] : saved) {
    removeAttributeFromMutation(handle, attrName);
    applyTypedAttribute(handle, attrName);
  }
  auto& restored = handle.get_or_emplace<donner::components::AttributesComponent>();
  for (const auto& [attrName, val] : saved) {
    restored.setAttribute(*handle.registry(), attrName, val);
  }
}

void ReapplyAllAttributesAfterBudgetRecovery(EntityHandle handle,
                                             SetAttributeFromMutationFn setAttributeFromMutation,
                                             AttributeFromMutationFn applyTypedAttribute) {
  const auto* attrs = handle.try_get<donner::components::AttributesComponent>();
  if (attrs == nullptr) {
    return;
  }
  std::vector<std::pair<xml::XMLQualifiedName, RcString>> entries;
  for (const xml::XMLQualifiedNameRef& attrName : attrs->attributes()) {
    if (const std::optional<RcString> val = attrs->getAttribute(attrName)) {
      entries.emplace_back(
          xml::XMLQualifiedName(RcString(attrName.namespacePrefix), RcString(attrName.name)), *val);
    }
  }
  for (const auto& [attrName, val] : entries) {
    bool consumed = false;
    setAttributeFromMutation(handle, attrName, val, &consumed, true);
    if (!consumed) {
      applyTypedAttribute(handle, attrName);
    }
  }
}

std::vector<Entity> CollectAttachedElementsPreOrder(const Registry& registry, Entity root) {
  std::vector<Entity> result;
  if (root == entt::null || !registry.valid(root)) {
    return result;
  }
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (!registry.valid(cur)) {
      continue;
    }
    if (registry.all_of<components::ElementTypeComponent>(cur)) {
      result.push_back(cur);
    }
    if (const auto* tree = registry.try_get<donner::components::TreeComponent>(cur)) {
      for (Entity child = tree->lastChild(); child != entt::null;
           child = registry.get<donner::components::TreeComponent>(child).previousSibling()) {
        stack.push_back(child);
      }
    }
  }
  return result;
}

bool RebalanceDocumentAttributeBudgets(Registry& registry, Entity targetEntity,
                                       SetAttributeFromMutationFn setAttributeFromMutation,
                                       AttributeFromMutationFn removeAttributeFromMutation,
                                       AttributeFromMutationFn applyTypedAttribute) {
  auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
  if (docCtx == nullptr) {
    return false;
  }
  auto& budget = registry.ctx().get<components::ParsedPayloadResourceBudget>();
  const std::vector<Entity> elements =
      CollectAttachedElementsPreOrder(registry, docCtx->rootEntity);
  const std::unordered_set<Entity> attachedElements(elements.begin(), elements.end());
  std::erase_if(docCtx->overAttributeBudgetEntities,
                [&](Entity entity) { return !attachedElements.contains(entity); });
  for (const Entity entity : elements) {
    (void)budget.reserve(entity, 0, components::ParsedPayloadResourceBudget::Category::Attribute);
  }
  for (const Entity entity : elements) {
    const EntityHandle h(registry, entity);
    if (SyncAttributeBudgetForEntity(h, /*recordDiagnostic=*/true)) {
      if (docCtx->overAttributeBudgetEntities.erase(entity) > 0) {
        ReapplyAllAttributesAfterBudgetRecovery(h, setAttributeFromMutation, applyTypedAttribute);
      }
    } else {
      docCtx->overAttributeBudgetEntities.insert(entity);
      ClearTypedAttributesForOverBudgetEntity(h, removeAttributeFromMutation, applyTypedAttribute);
    }
  }
  return !docCtx->overAttributeBudgetEntities.contains(targetEntity);
}

bool IsEntityAttachedToDocumentRoot(const Registry& registry, Entity rootEntity, Entity entity) {
  for (Entity cur = entity; cur != entt::null && registry.valid(cur);) {
    if (cur == rootEntity) {
      return true;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(cur);
    if (tree == nullptr) {
      break;
    }
    cur = tree->parent();
  }
  return false;
}

bool EnsureAttributeBudgetOrClear(EntityHandle handle,
                                  SetAttributeFromMutationFn setAttributeFromMutation,
                                  AttributeFromMutationFn removeAttributeFromMutation,
                                  AttributeFromMutationFn applyTypedAttribute) {
  auto* docCtx = handle.registry()->ctx().find<components::SVGDocumentContext>();
  if (docCtx != nullptr &&
      !IsEntityAttachedToDocumentRoot(*handle.registry(), docCtx->rootEntity, handle.entity())) {
    if (!SyncAttributeBudgetForEntity(handle, /*recordDiagnostic=*/true)) {
      ClearTypedAttributesForOverBudgetEntity(handle, removeAttributeFromMutation,
                                              applyTypedAttribute);
      return false;
    }
    return true;
  }
  if (!SyncAttributeBudgetForEntity(handle, /*recordDiagnostic=*/false) ||
      (docCtx != nullptr && !docCtx->overAttributeBudgetEntities.empty())) {
    return RebalanceDocumentAttributeBudgets(*handle.registry(), handle.entity(),
                                             setAttributeFromMutation, removeAttributeFromMutation,
                                             applyTypedAttribute);
  }
  return true;
}

void ApplySvgModelAttribute(const std::weak_ptr<DocumentState>& weakState, EntityHandle handle,
                            const xml::XMLQualifiedNameRef& name, bool removed,
                            bool markSettledTransformPaint,
                            SetAttributeFromMutationFn setAttributeFromMutation,
                            AttributeFromMutationFn removeAttributeFromMutation,
                            AttributeFromMutationFn applyTypedAttribute,
                            ReconcileNamespaceFn reconcileNamespace) {
  if (!handle.valid() || !handle.all_of<components::ElementTypeComponent>()) {
    return;
  }
  if (!EnsureAttributeBudgetOrClear(handle, setAttributeFromMutation, removeAttributeFromMutation,
                                    applyTypedAttribute)) {
    return;
  }
  if (IsNamespaceDeclaration(name)) {
    if (SVGDocumentHandle state = weakState.lock()) {
      reconcileNamespace(std::move(state), handle, name);
    }
    return;
  }
  if (removed) {
    removeAttributeFromMutation(handle, name);
    applyTypedAttribute(handle, name);
    return;
  }
  const auto* attributes = handle.try_get<donner::components::AttributesComponent>();
  const std::optional<RcString> value =
      attributes != nullptr ? attributes->getAttribute(name) : std::nullopt;
  if (!value.has_value()) {
    return;
  }
  bool consumedAsPresentationAttribute = false;
  setAttributeFromMutation(handle, name, *value, &consumedAsPresentationAttribute,
                           markSettledTransformPaint);
  if (!consumedAsPresentationAttribute) {
    applyTypedAttribute(handle, name);
  }
}

std::optional<xml::XMLNode> ResolveContentTargetNode(EntityHandle handle) {
  if (!handle.valid()) {
    return std::nullopt;
  }
  std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(handle);
  if (!node.has_value() &&
      handle.all_of<components::ElementTypeComponent, donner::components::TreeComponent>()) {
    const auto* docCtx = handle.registry()->ctx().find<components::SVGDocumentContext>();
    if (docCtx != nullptr) {
      xml::XMLDocument xmlDoc =
          xml::internal::EnsureXMLDocumentFromRegistry(docCtx->sharedRegistry());
      node = xml::XMLNode::CreateElementNodeOn(
          xmlDoc, handle, handle.get<donner::components::TreeComponent>().tagName());
    }
  }
  if (!node.has_value()) {
    return std::nullopt;
  }
  if (node->type() == xml::XMLNode::Type::Data || node->type() == xml::XMLNode::Type::CData) {
    return node->parentElement();
  }
  return node;
}

bool IsDescriptiveElementType(ElementType elementType) {
  return elementType == ElementType::Title || elementType == ElementType::Desc ||
         elementType == ElementType::Metadata;
}

std::size_t CountDescriptiveProjectionChunks(EntityHandle ancestor) {
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(ancestor);
  if (!node.has_value()) {
    return 0;
  }
  std::size_t chunks = 0;
  for (std::optional<xml::XMLNode> child = node->firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData ||
        child->type() == xml::XMLNode::Type::Element) {
      ++chunks;
    }
  }
  return chunks;
}

void ResetOverLimitDescriptiveComponent(EntityHandle ancestor, std::string_view reason) {
  auto& budget = ancestor.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  ancestor.get_or_emplace<components::DescriptiveTextComponent>().text = RcString("");
  (void)budget.reserve(ancestor.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::ProjectedText);
  RecordModelHookDiagnostic(*ancestor.registry(),
                            ParseDiagnostic::Error(RcString(reason), FallbackRange()));
}

void UpdateDescriptiveAncestorWithinBudget(EntityHandle ancestor) {
  const auto& docCtx = ancestor.registry()->ctx().get<components::SVGDocumentContext>();
  const std::size_t chunkCount = CountDescriptiveProjectionChunks(ancestor);
  if (chunkCount > docCtx.maximumContentProjectionChunks) {
    ResetOverLimitDescriptiveComponent(ancestor, "Descriptive text content has too many chunks");
    return;
  }
  const RcString text(details::ReadTextContent(ancestor));
  auto& budget = ancestor.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> bytes =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(text.size(),
                                                                             chunkCount);
  if (!bytes.has_value() ||
      !budget.reserve(ancestor.entity(), *bytes,
                      components::ParsedPayloadResourceBudget::Category::ProjectedText)) {
    if (!bytes.has_value()) {
      budget.recordRejection();
    }
    ResetOverLimitDescriptiveComponent(
        ancestor, "Descriptive text content exceeds the document parsed-payload budget");
    return;
  }
  ancestor.get_or_emplace<components::DescriptiveTextComponent>().text = text;
}

void UpdateDescriptiveAncestors(EntityHandle start) {
  Registry& registry = *start.registry();
  for (Entity current = start.entity(); current != entt::null;
       current = registry.get<donner::components::TreeComponent>(current).parent()) {
    const EntityHandle ancestor(registry, current);
    const auto* type = ancestor.try_get<components::ElementTypeComponent>();
    if (type != nullptr && IsDescriptiveElementType(type->type())) {
      UpdateDescriptiveAncestorWithinBudget(ancestor);
    }
  }
}

void ApplySvgModelContents(EntityHandle handle) {
  const std::optional<xml::XMLNode> targetNode = ResolveContentTargetNode(handle);
  if (!targetNode.has_value()) {
    return;
  }
  const EntityHandle target = targetNode->entityHandle();
  const auto* type = target.try_get<components::ElementTypeComponent>();
  if (type == nullptr) {
    return;
  }
  const auto* docCtx = handle.registry()->ctx().find<const components::SVGDocumentContext>();
  const bool suppressed = docCtx != nullptr && docCtx->suppressProjectedContentRefreshDepth > 0;
  if (!suppressed) {
    if (type->type() == ElementType::Style) {
      (void)components::GetOrCreateStylesheet(target);
      if (auto diag = ParseNewStyleContents(target, *targetNode)) {
        RecordModelHookDiagnostic(*handle.registry(), std::move(*diag));
      } else {
        MarkStylesheetChanged(target);
      }
    } else if (target.all_of<components::TextComponent>()) {
      if (auto diag = ProjectTextContents(target, *targetNode)) {
        RecordModelHookDiagnostic(*handle.registry(), std::move(*diag));
      }
      (void)components::InvalidateTextLayout(target);
    }
    UpdateDescriptiveAncestors(target);
  }
  components::TreeMutation::InvalidateTextContentStyles(target);
}

void UpdateNamespaceMembershipForSubtree(EntityHandle root) {
  Registry& registry = *root.registry();
  const auto* nsCtx = registry.ctx().find<xml::components::XMLNamespaceContext>();
  if (nsCtx == nullptr) {
    return;
  }
  std::vector<Entity> stack{root.entity()};
  while (!stack.empty()) {
    const Entity current = stack.back();
    stack.pop_back();
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (tree == nullptr) {
      continue;
    }
    if (auto* type = registry.try_get<components::ElementTypeComponent>(current)) {
      const xml::XMLQualifiedName& tag = tree->tagName();
      type->setInSvgNamespace(nsCtx->getNamespaceUri(registry, current, tag.namespacePrefix) ==
                              xml::components::kSvgNamespaceUri);
    }
    for (Entity child = tree->firstChild(); child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
      stack.push_back(child);
    }
  }
}

bool CanUpdateNamespaceMembership(const Registry& registry, Entity parent) {
  const auto* docCtx = registry.ctx().find<const components::SVGDocumentContext>();
  if (docCtx == nullptr || docCtx->suppressProjectedContentRefreshDepth > 0 ||
      docCtx->rootEntity == entt::null || !registry.valid(docCtx->rootEntity)) {
    return false;
  }
  const auto* nsCtx = registry.ctx().find<xml::components::XMLNamespaceContext>();
  const auto* rootTree = registry.try_get<donner::components::TreeComponent>(docCtx->rootEntity);
  if (nsCtx == nullptr || rootTree == nullptr) {
    return false;
  }
  return nsCtx->getNamespaceUri(registry, docCtx->rootEntity, rootTree->tagName().namespacePrefix)
             .has_value() &&
         IsEntityAttachedToDocumentRoot(registry, docCtx->rootEntity, parent);
}

void UpdateInsertedElementNamespaceMembership(EntityHandle parent, EntityHandle child) {
  if (!parent.valid() || !child.valid() || !child.all_of<components::ElementTypeComponent>()) {
    return;
  }
  if (!CanUpdateNamespaceMembership(*parent.registry(), parent.entity())) {
    return;
  }
  UpdateNamespaceMembershipForSubtree(child);
}

void InstallTreeModelHooks(donner::components::TreeMutationContext& treeMutations,
                           const std::weak_ptr<DocumentState>& weakState,
                           SetAttributeFromMutationFn setAttributeFromMutation,
                           AttributeFromMutationFn removeAttributeFromMutation,
                           AttributeFromMutationFn applyTypedAttribute,
                           ReconcileNamespaceFn reconcileNamespace) {
  auto& hooks = treeMutations.modelHooks;
  hooks.acquireWriteBatch = [weakState]() -> std::shared_ptr<void> {
    SVGDocumentHandle state = weakState.lock();
    return state ? std::make_shared<SvgWriteBatch>(std::move(state)) : nullptr;
  };
  hooks.onInsert = [](EntityHandle parent, EntityHandle child, EntityHandle reference) {
    components::TreeMutation::InsertBefore(parent, child, reference);
    UpdateInsertedElementNamespaceMembership(parent, child);
  };
  hooks.onRemove = [](EntityHandle parent, EntityHandle child) {
    components::TreeMutation::RemoveChild(parent, child);
  };
  hooks.onReplaceElement = [](EntityHandle oldElement, EntityHandle newElement) {
    components::TreeMutation::ReplaceElementKeepingChildren(oldElement, newElement);
  };
  hooks.applyAttribute = [weakState, setAttributeFromMutation, removeAttributeFromMutation,
                          applyTypedAttribute, reconcileNamespace](
                             EntityHandle handle, const xml::XMLQualifiedNameRef& name,
                             bool removed, bool markSettledTransformPaint) {
    ApplySvgModelAttribute(weakState, handle, name, removed, markSettledTransformPaint,
                           setAttributeFromMutation, removeAttributeFromMutation,
                           applyTypedAttribute, reconcileNamespace);
  };
  hooks.applyContents = [](EntityHandle handle) { ApplySvgModelContents(handle); };
  hooks.bumpRevision = [weakState](EntityHandle) {
    if (const SVGDocumentHandle state = weakState.lock()) {
      state->bumpMutationRevision();
    }
  };
}

void InstallRemovedNodeCallbacks(donner::components::TreeMutationContext& treeMutations,
                                 const std::weak_ptr<DocumentState>& weakState) {
  treeMutations.retainRemovedNodes = [weakState]() -> std::shared_ptr<void> {
    SVGDocumentHandle state = weakState.lock();
    return state ? std::make_shared<RetainedNodes>(std::move(state)) : nullptr;
  };
  treeMutations.freeRemovedNodes = [weakState]() {
    if (const SVGDocumentHandle state = weakState.lock()) {
      FreeRemovedNodes(*state);
    }
  };
}

}  // namespace

SVGDocument::SVGDocument(SVGDocumentHandle documentState, Settings settings,
                         EntityHandle ontoEntityHandle)
    : documentState_(std::move(documentState)) {
  Registry& registry = documentState_->registry();
  std::shared_ptr<components::DocumentResourceFamilyBudget> resourceFamily =
      settings.resourceFamilyBudget;
  if (!resourceFamily) {
    if (const auto* existing = registry.ctx().find<components::DocumentResourceFamilyContext>()) {
      resourceFamily = existing->budget;
    } else {
      resourceFamily = std::make_shared<components::DocumentResourceFamilyBudget>();
    }
  }
  if (!registry.ctx().contains<components::DocumentResourceFamilyContext>()) {
    registry.ctx().emplace<components::DocumentResourceFamilyContext>(resourceFamily);
  }
  if (!registry.ctx().contains<components::ParsedPayloadResourceBudget>()) {
    registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
        components::ParsedPayloadResourceBudget::Limits{}, resourceFamily);
  }
  // TreeMutationContext is now always installed (XMLDocument's ctor installs the basic-XML
  // defaults when the registry is created via the XML path); on a fresh SVG-only registry we
  // install it here, then override the individual callbacks with the SVG-specific implementations
  // that layer invalidation and lifetime tracking on top of the tree mutations.
  if (!registry.ctx().contains<donner::components::TreeMutationContext>()) {
    registry.ctx().emplace<donner::components::TreeMutationContext>();
  }
  auto& treeMutations = registry.ctx().get<donner::components::TreeMutationContext>();
  treeMutations.insertBefore = components::TreeMutation::InsertBefore;
  treeMutations.appendChild = components::TreeMutation::AppendChild;
  treeMutations.replaceChild = components::TreeMutation::ReplaceChild;
  treeMutations.removeChild = components::TreeMutation::RemoveChild;
  treeMutations.remove = components::TreeMutation::Remove;
  treeMutations.setValue = components::TreeMutation::SetValue;
  InstallRemovedNodeCallbacks(treeMutations, documentState_);
  treeMutations.isRetainedWhenDetached = components::NodeLifetimeCollector::IsRetained;
  // The registry owns this callback, so it must not keep the document alive.
  treeMutations.directChange = [weakState = std::weak_ptr<DocumentState>(documentState_)](
                                   const std::function<void()>& change, EntityHandle insertedNode) {
    if (SVGDocumentHandle state = weakState.lock()) {
      SVGDocument(std::move(state)).applyDirectXMLChange(change, insertedNode);
    } else {
      change();
    }
  };

  auto& ctx = registry.ctx().emplace<components::SVGDocumentContext>(
      components::SVGDocumentContext::InternalCtorTag{}, documentState_);
  ctx.invalidateTextLayout = [](EntityHandle handle) {
    (void)components::InvalidateTextLayout(handle);
  };
  if (ontoEntityHandle) {
    ctx.rootEntity = SVGSVGElement::CreateOn(ontoEntityHandle, settings.userAgentStylesheet)
                         .unsafeEntityHandle()
                         .entity();
  } else if (!settings.userAgentStylesheet.empty()) {
    DocumentMutationBatch mutation = SVGElement::CreateElementMutationBatch(*this);
    DocumentWriteAccess& access = mutation.access();
    ctx.rootEntity =
        SVGSVGElement::CreateOn(SVGElement::CreateEmptyEntity(access), settings.userAgentStylesheet)
            .unsafeEntityHandle()
            .entity();
  } else {
    ctx.rootEntity = SVGSVGElement::Create(*this).unsafeEntityHandle().entity();
  }
  registry.get_or_emplace<components::NodeLifetimeComponent>(ctx.rootEntity).markAttached();

  components::ResourceManagerContext& resourceCtx =
      registry.ctx().emplace<components::ResourceManagerContext>(registry);
  resourceCtx.setResourceLoader(std::move(settings.resourceLoader));
  resourceCtx.setProcessingMode(settings.processingMode);
  if (settings.svgParseCallback) {
    resourceCtx.setSvgParseCallback(std::move(settings.svgParseCallback));
  }

  registry.ctx().emplace<xml::components::XMLNamespaceContext>(registry);
  ensureTreeModelHooks(registry);
}

std::optional<SVGDocument::ResourcePolicySnapshot> SVGDocument::resourcePolicySnapshot() const {
  return withReadAccess([&](DocumentReadAccess&) -> std::optional<ResourcePolicySnapshot> {
    const auto& contexts = registry().ctx();
    const auto* resources = contexts.find<components::ResourceManagerContext>();
    const auto* family = contexts.find<components::DocumentResourceFamilyContext>();
    const auto* payload = contexts.find<components::ParsedPayloadResourceBudget>();
    if (!resources || !family || !family->budget || !payload ||
        payload->familyBudget() != family->budget) {
      return std::nullopt;
    }
    return ResourcePolicySnapshot{resources->cacheGeneration(), family->budget,
                                  payload->maximumRetainedBytes()};
  });
}

SVGDocument::SVGDocument() : SVGDocument(Settings()) {}

SVGDocument::SVGDocument(Settings settings)
    : SVGDocument(std::make_shared<DocumentState>(), std::move(settings), EntityHandle()) {}

SVGDocumentMutation::SVGDocumentMutation(SVGDocument document, DocumentWriteAccess& access)
    : document_(std::move(document)), access_(&access) {}

DocumentWriteAccess& SVGDocumentMutation::access() const {
  return *access_;
}

void SVGDocumentMutation::setCanvasSize(int width, int height) {
  document_.setCanvasSize(width, height);
}

void SVGDocumentMutation::useAutomaticCanvasSize() {
  document_.useAutomaticCanvasSize();
}

Expected<void, DomError> SVGDocumentMutation::setAttribute(SVGElement element,
                                                           const xml::XMLQualifiedNameRef& name,
                                                           std::string_view value) {
  return element.setAttribute(name, value);
}

void SVGDocumentMutation::removeAttribute(SVGElement element,
                                          const xml::XMLQualifiedNameRef& name) {
  element.removeAttribute(name);
}

Expected<void, DomError> SVGDocumentMutation::insertBefore(
    SVGElement parent, const SVGElement& newNode, std::optional<SVGElement> referenceNode) {
  return parent.insertBefore(newNode, std::move(referenceNode));
}

Expected<void, DomError> SVGDocumentMutation::appendChild(SVGElement parent,
                                                          const SVGElement& child) {
  return parent.appendChild(child);
}

Expected<void, DomError> SVGDocumentMutation::replaceChild(SVGElement parent,
                                                           const SVGElement& newChild,
                                                           const SVGElement& oldChild) {
  return parent.replaceChild(newChild, oldChild);
}

Expected<void, DomError> SVGDocumentMutation::removeChild(SVGElement parent,
                                                          const SVGElement& child) {
  return parent.removeChild(child);
}

void SVGDocumentMutation::remove(SVGElement element) {
  element.remove();
}

EntityHandle SVGDocument::rootEntityHandle() const {
  DocumentReadAccess access = documentState_->read();
  Registry& registry = access.registry();
  return EntityHandle(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity);
}

SVGSVGElement SVGDocument::svgElement() const {
  return SVGSVGElement(rootEntityHandle());
}

namespace {

void PrepareRootSizingForCanvas(Registry& registry, bool includePendingFullRestyle = true);
bool HasAuthorStylesheet(const Registry& registry);

}  // namespace

void SVGDocument::setCanvasSize(int width, int height) {
  assert(width > 0 && height > 0);
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  auto& documentContext = registry.ctx().get<components::SVGDocumentContext>();
  if (documentContext.canvasSize == Vector2i(width, height)) {
    // No-op when the stored explicit canvas size is unchanged: do not
    // invalidate the render tree (that invalidation cascades into a full
    // restyle + render-tree rebuild + full recompose on the next rendered
    // frame) and do not commit a mutation revision. Callers (e.g. per-frame
    // viewport sync) cannot cheaply detect this themselves: the canvasSize()
    // getter returns the *derived* canvas-scaled document size, which does
    // not round-trip with the value stored here.
    PrepareRootSizingForCanvas(registry);
    mutation.cancel();
    return;
  }
  const auto* renderState = registry.ctx().find<components::RenderTreeState>();
  const bool hadPendingFullRestyle =
      renderState && renderState->needsFullStyleRecompute && !renderState->preRenderLayoutCurrent &&
      (HasAuthorStylesheet(registry) ||
       !registry.view<const components::ComputedStyleComponent>().empty());
  components::RenderingContext(registry).invalidateRenderTree();
  documentContext.canvasSize = Vector2i(width, height);
  const bool stylesheetsChanged = components::UpdateStylesheetMedia(registry);
  PrepareRootSizingForCanvas(registry, hadPendingFullRestyle || stylesheetsChanged);
}

namespace {

bool NeedsDeclarativeRenderTreeInvalidation(const Registry& registry) {
  const auto* renderState = registry.ctx().find<components::RenderTreeState>();
  if (renderState == nullptr || !renderState->hasBeenBuilt) {
    return true;
  }
  return components::HasAnimationState(registry);
}

/// Set the document time, so that the next draw decodes the animated image frames for it.
void SetDocumentTime(Registry& registry, double seconds) {
  registry.ctx().get<components::SVGDocumentContext>().documentTime = seconds;
  if (auto* renderState = registry.ctx().find<components::RenderTreeState>()) {
    renderState->imagesAdvancedAheadOfDraw = false;
  }
}

}  // namespace

void SVGDocument::setTime(double seconds) {
  if (!std::isfinite(seconds)) {
    return;
  }
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  if (registry.ctx().get<components::SVGDocumentContext>().documentTime == seconds) {
    // No-op when the time is unchanged: avoid a spurious render-tree invalidation and mutation
    // revision bump.
    mutation.cancel();
    return;
  }
  SetDocumentTime(registry, seconds);
  if (NeedsDeclarativeRenderTreeInvalidation(registry)) {
    components::RenderingContext(registry).invalidateRenderTree();
  } else {
    components::MarkAnimatedImagesAtTime(registry, seconds);
  }
}

bool SVGDocument::dispatchMouseEvent(EventType type, const SVGElement& target,
                                     std::span<const SVGElement> instancePath) {
  return dispatchAnimationEventImpl(EventTypeName(type), target, eventBubbles(type), instancePath);
}

bool SVGDocument::dispatchAnimationEvent(std::string_view name, const SVGElement& target,
                                         bool bubbles) {
  return dispatchAnimationEventImpl(name, target, bubbles, {});
}

bool SVGDocument::dispatchAnimationEventImpl(std::string_view name, const SVGElement& target,
                                             bool bubbles,
                                             std::span<const SVGElement> instancePath) {
  DocumentMutationBatch mutation(*documentState_, true);
  Registry& registry = mutation.access().registry();
  if (target.handle_.unsafeRegistry() != &registry || instancePath.size() > 128) {
    mutation.cancel();
    return false;
  }
  const EntityHandle handle = target.unsafeEntityHandle();
  if (!handle.valid() ||
      registry.get<components::NodeLifetimeComponent>(handle.entity()).treeState !=
          components::NodeLifetimeComponent::TreeState::Attached ||
      registry.ctx().get<components::ResourceManagerContext>().processingMode() !=
          ProcessingMode::DynamicInteractive) {
    mutation.cancel();
    return false;
  }
  SmallVector<Entity, 8> instanceEntities;
  for (const auto& element : instancePath) {
    if (element.handle_.unsafeRegistry() != &registry) {
      mutation.cancel();
      return false;
    }
    const auto source = element.unsafeEntityHandle();
    if (!source.valid() ||
        registry.get<components::NodeLifetimeComponent>(source.entity()).treeState !=
            components::NodeLifetimeComponent::TreeState::Attached) {
      mutation.cancel();
      return false;
    }
    instanceEntities.push_back(source.entity());
  }
  if (!components::AnimationSystem().dispatchEvent(
          registry, handle.entity(), name, bubbles,
          registry.ctx().get<components::SVGDocumentContext>().documentTime,
          std::span<const Entity>(instanceEntities.data(), instanceEntities.size()))) {
    mutation.cancel();
    return false;
  }
  components::RenderingContext(registry).invalidateRenderTree();
  return true;
}

bool SVGDocument::beginAnimation(const SVGElement& animation, double offset) {
  return scheduleAnimationBoundary(animation, offset, true);
}

bool SVGDocument::endAnimation(const SVGElement& animation, double offset) {
  return scheduleAnimationBoundary(animation, offset, false);
}

namespace {

bool IsAttachedAnimation(EntityHandle handle) {
  return handle.valid() && handle.all_of<components::AnimationTimingComponent>() &&
         handle.get<components::NodeLifetimeComponent>().treeState ==
             components::NodeLifetimeComponent::TreeState::Attached;
}

bool RecordAnimationBoundary(components::AnimationStateComponent* state, bool begin, double time) {
  if (!state || !components::InsertAnimationInstance(
                    begin ? state->eventBeginTimes : state->eventEndTimes, time)) {
    return false;
  }
  // An end that ended no interval came before this begin, and must not end the new interval.
  if (begin && std::ranges::find(state->intervals, time, &components::AnimationInterval::end) ==
                   state->intervals.end()) {
    std::erase(state->eventEndTimes, time);
  }
  return true;
}

bool ValidAnimationRepeatStep(double index, double time, double previous, std::size_t steps) {
  return std::isfinite(index) && index < 9007199254740992.0 && time > previous && steps <= 4096;
}

class AnimationEventCollector {
public:
  AnimationEventCollector(double from, double to) : from_(from), to_(to) {}

  bool interval(const SVGElement& animation, const components::AnimationInterval& interval,
                double duration) {
    return add(animation, SVGAnimationEvent::Type::Begin, interval.begin) &&
           add(animation, SVGAnimationEvent::Type::End, interval.end) &&
           repeats(animation, interval, duration);
  }

  SVGAnimationEventBatch finish() {
    std::stable_sort(events_.begin(), events_.end(),
                     [](const auto& a, const auto& b) { return a.time < b.time; });
    return {std::move(events_), true};
  }

private:
  bool add(const SVGElement& animation, SVGAnimationEvent::Type type, double time,
           uint64_t repeat = 0) {
    if (time <= from_ || time > to_ || !std::isfinite(time)) {
      return true;
    }
    if (events_.size() >= 4096) {
      return false;
    }
    events_.push_back({animation, type, time, repeat});
    return true;
  }

  bool repeats(const SVGElement& animation, const components::AnimationInterval& interval,
               double duration) {
    if (!(duration > 0) || !std::isfinite(duration) || to_ <= interval.begin) {
      return true;
    }
    const double end = std::min(interval.end, interval.begin + interval.repeatDuration);
    if (from_ >= end) {
      return true;
    }
    double index = std::max(1.0, std::floor((from_ - interval.begin) / duration) + 1);
    if (!std::isfinite(index) || index >= 9007199254740992.0) {
      return false;
    }
    double previous = from_;
    std::size_t steps = 0;
    for (double time = interval.begin + index * duration; time <= to_ && time < end;
         time = interval.begin + (++index) * duration) {
      if (!ValidAnimationRepeatStep(index, time, previous, ++steps) ||
          !add(animation, SVGAnimationEvent::Type::Repeat, time, static_cast<uint64_t>(index))) {
        return false;
      }
      previous = time;
    }
    return true;
  }

  double from_;
  double to_;
  std::vector<SVGAnimationEvent> events_;
};

}  // namespace

bool SVGDocument::scheduleAnimationBoundary(const SVGElement& animation, double offset,
                                            bool begin) {
  DocumentMutationBatch mutation(*documentState_, true);
  Registry& registry = mutation.access().registry();
  if (!std::isfinite(offset) || animation.handle_.unsafeRegistry() != &registry ||
      registry.ctx().get<components::ResourceManagerContext>().processingMode() !=
          ProcessingMode::DynamicInteractive) {
    mutation.cancel();
    return false;
  }
  const EntityHandle handle = animation.unsafeEntityHandle();
  if (!IsAttachedAnimation(handle)) {
    mutation.cancel();
    return false;
  }
  const double time = registry.ctx().get<components::SVGDocumentContext>().documentTime;
  const auto animations = components::CollectAnimationEntities(
      registry, components::AnimationCollectionMode::DiscardExcludedState);
  if (std::find(animations.begin(), animations.end(), handle.entity()) == animations.end() ||
      !components::ResolveAnimationTimeline(registry, animations, time, time + offset)) {
    mutation.cancel();
    return false;
  }
  auto* state = registry.try_get<components::AnimationStateComponent>(handle.entity());
  if (!RecordAnimationBoundary(state, begin, time + offset)) {
    mutation.cancel();
    return false;
  }
  components::RenderingContext(registry).invalidateRenderTree();
  return true;
}

SVGAnimationEventBatch SVGDocument::animationEvents(double from, double to) {
  if (!std::isfinite(from) || !std::isfinite(to) || from > to) {
    return {{}, false};
  }
  DocumentWriteAccess access = documentState_->write();
  Registry& registry = access.registry();
  if (registry.ctx().get<components::ResourceManagerContext>().processingMode() ==
      ProcessingMode::SecureStatic) {
    return {};
  }
  const auto animations = components::CollectAnimationEntities(
      registry, components::AnimationCollectionMode::DiscardExcludedState);
  if (!components::ResolveAnimationTimeline(
          registry, animations, registry.ctx().get<components::SVGDocumentContext>().documentTime,
          to)) {
    return {{}, false};
  }
  AnimationEventCollector collector(from, to);
  for (Entity entity : animations) {
    const auto& state = registry.get<components::AnimationStateComponent>(entity);
    for (const auto& interval : state.intervals) {
      if (!collector.interval(SVGElement::CreateFromEntityHandle(EntityHandle(registry, entity)),
                              interval, state.simpleDuration)) {
        return {{}, false};
      }
    }
  }
  return collector.finish();
}

void SVGDocument::restartAnimations() {
  DocumentMutationBatch mutation(*documentState_, true);
  Registry& registry = mutation.access().registry();
  registry.clear<components::AnimationStateComponent>();
  SetDocumentTime(registry, 0.0);
  if (NeedsDeclarativeRenderTreeInvalidation(registry)) {
    components::RenderingContext(registry).invalidateRenderTree();
  } else {
    components::RestartAnimatedImages(registry);
  }
}

double SVGDocument::currentTime() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().documentTime;
}

Transform2d SVGDocument::canvasFromDocumentTransform() const {
  DocumentReadAccess access = documentState_->read();
  return components::LayoutSystem().getCanvasFromDocumentTransform(access.registry());
}

void SVGDocument::setCurrentView(std::string_view id) {
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  auto& documentContext = registry.ctx().get<components::SVGDocumentContext>();
  if (documentContext.currentViewId == id) {
    mutation.cancel();
    return;
  }
  documentContext.currentViewId = RcString(id);
  components::UpdateCurrentView(registry, documentContext.currentViewId);
  components::LayoutSystem().invalidateCanvasTransform(registry);
}

RcString SVGDocument::currentView() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().currentViewId;
}

void SVGDocument::setUserLanguages(std::vector<RcString> languages) {
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  auto& documentContext = registry.ctx().get<components::SVGDocumentContext>();
  if (documentContext.userLanguages == languages) {
    mutation.cancel();
    return;
  }
  // Changing the language list changes which conditional-processing branches render, so the render
  // tree (and any downstream text layout) must be rebuilt.
  components::RenderingContext(registry).invalidateRenderTree();
  documentContext.userLanguages = std::move(languages);
}

std::vector<RcString> SVGDocument::userLanguages() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().userLanguages;
}

void SVGDocument::setSupportedExtensions(std::vector<RcString> extensions) {
  extensions = components::NormalizeSupportedExtensions(std::move(extensions));
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  auto& documentContext = registry.ctx().get<components::SVGDocumentContext>();
  if (documentContext.supportedExtensions == extensions) {
    mutation.cancel();
    return;
  }
  // Changing the declared extensions changes which conditional-processing branches render, the
  // same render-tree rebuild a language change needs.
  components::RenderingContext(registry).invalidateRenderTree();
  documentContext.supportedExtensions = std::move(extensions);
}

std::vector<RcString> SVGDocument::supportedExtensions() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().supportedExtensions;
}

void SVGDocument::useAutomaticCanvasSize() {
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  components::RenderingContext(registry).invalidateRenderTree();
  registry.ctx().get<components::SVGDocumentContext>().canvasSize = std::nullopt;
  std::ignore = components::UpdateStylesheetMedia(registry);
}

void SVGDocument::setMediaSettings(const css::MediaSettings& settings) {
  DocumentMutationBatch mutation(*documentState_, true);
  Registry& registry = mutation.access().registry();
  const auto& documentContext = registry.ctx().get<components::SVGDocumentContext>();
  css::MediaSettings usedSettings = settings;
  if (!(usedSettings.resolution > 0.0)) {
    usedSettings.resolution = css::MediaSettings().resolution;
  }
  if (documentContext.mediaSettings == usedSettings) {
    mutation.cancel();
    return;
  }
  // The images and external documents drawn by this one can depend on the settings even if its own
  // stylesheets do not.
  components::RenderingContext renderingContext(registry);
  renderingContext.setMedia(usedSettings, documentContext.mediaViewport);
  renderingContext.invalidateRenderTree();
}

css::MediaSettings SVGDocument::mediaSettings() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().mediaSettings;
}

namespace {

bool OptionalLengthNeedsRootStyle(const std::optional<Lengthd>& length) {
  if (!length.has_value()) {
    return false;
  }
  return length->usesFontMetricUnit() || length->unit == Lengthd::Unit::Em ||
         length->unit == Lengthd::Unit::Rem || length->hasMathExpr();
}

bool RootSvgNeedsFontMetrics(Registry& registry) {
  return components::LayoutSystem().rootSizeUsesFontMetricUnits(registry);
}

bool HasPendingRootLayout(const Registry& registry) {
  const auto* state = registry.ctx().find<components::RenderTreeState>();
  return state && state->needsFullStyleRecompute && !state->preRenderLayoutCurrent;
}

bool HasAuthorStylesheet(const Registry& registry) {
  for (const auto& stylesheet : registry.view<const components::StylesheetComponent>().each()) {
    if (!std::get<1>(stylesheet).isUserAgentStylesheet) {
      return true;
    }
  }
  return false;
}

bool PendingRootLayoutNeedsPreparation(const Registry& registry, bool includePendingFullRestyle) {
  return includePendingFullRestyle && HasPendingRootLayout(registry) &&
         (HasAuthorStylesheet(registry) ||
          !registry.view<const components::ComputedStyleComponent>().empty());
}

bool RootSvgNeedsStyleComputation(const Registry& registry, bool includePendingFullRestyle = true) {
  if (PendingRootLayoutNeedsPreparation(registry, includePendingFullRestyle)) {
    // A fixed canvas still fits the document's intrinsic aspect ratio.
    return true;
  }
  const auto& ctx = registry.ctx().get<components::SVGDocumentContext>();
  if (registry.all_of<components::ComputedStyleComponent>(ctx.rootEntity)) {
    return false;
  }
  if (const auto* style = registry.try_get<components::StyleComponent>(ctx.rootEntity)) {
    const auto& unparsed = style->properties().unparsedProperties;
    if (unparsed.contains(RcString("width")) || unparsed.contains(RcString("height"))) {
      return true;
    }
  }
  if (HasAuthorStylesheet(registry)) {
    return true;
  }
  if (!registry.all_of<components::SizedElementComponent>(ctx.rootEntity)) {
    return false;
  }
  const components::SizedElementProperties properties =
      components::PresentedSizedElementProperties(registry, ctx.rootEntity);
  return OptionalLengthNeedsRootStyle(properties.width.get()) ||
         OptionalLengthNeedsRootStyle(properties.height.get());
}

void PrepareRootSizingForCanvas(Registry& registry, bool includePendingFullRestyle) {
  if (RootSvgNeedsStyleComputation(registry, includePendingFullRestyle)) {
    if (includePendingFullRestyle) {
      components::LayoutSystem::preparePendingLayoutForPublicQuery(registry);
    }
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    std::ignore = components::StyleSystem().computeStyle(
        EntityHandle(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity),
        disabledSink);
  }
  if (RootSvgNeedsFontMetrics(registry) && !registry.ctx().contains<FontMetricsProvider>()) {
    TextEngine::ensureDocumentFontsPrepared(registry);
  }
}

}  // namespace

Vector2i SVGDocument::canvasSize() const {
  DocumentReadAccess readAccess = documentState_->read();
  components::LayoutSystem layout;
  if (const auto cached = layout.cachedCanvasScaledDocumentSize(readAccess.registry())) {
    return *cached;
  }
  const bool needsStyle = RootSvgNeedsStyleComputation(readAccess.registry());
  const bool needsFontMetrics = !needsStyle && RootSvgNeedsFontMetrics(readAccess.registry()) &&
                                !readAccess.registry().ctx().contains<FontMetricsProvider>();
  if (needsStyle || needsFontMetrics) {
    if (auto writeAccess = readAccess.tryUpgrade()) {
      Registry& registry = writeAccess->registry();
      PrepareRootSizingForCanvas(registry);
      return layout.calculateCanvasScaledDocumentSize(
          registry, components::LayoutSystem::InvalidSizeBehavior::ReturnDefault,
          /*allowMutation=*/true);
    }
  }
  return layout.calculateCanvasScaledDocumentSize(
      readAccess.registry(), components::LayoutSystem::InvalidSizeBehavior::ReturnDefault,
      /*allowMutation=*/false);
}

std::optional<Vector2i> SVGDocument::canvasSizeOverride() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().canvasSize;
}

bool SVGDocument::operator==(const SVGDocument& other) const {
  return documentState_ == other.documentState_;
}

bool SVGDocument::hasPendingRenderInvalidation() const {
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const Registry& registry = documentState_->registry();
  const auto* state = registry.ctx().find<components::RenderTreeState>();
  if (state == nullptr || !state->hasBeenBuilt) {
    return false;
  }

  const auto dirtyView = registry.view<const components::DirtyFlagsComponent>();
  if (dirtyView.begin() != dirtyView.end()) {
    return true;
  }
  return state->hasUnrenderedChanges || state->needsFullRebuild || state->needsFullStyleRecompute ||
         state->needsInstanceRebuild;
}

std::size_t SVGDocument::elementCount() const {
  return withReadAccess([](DocumentReadAccess& access) {
    return access.registry().storage<components::ElementTypeComponent>().size();
  });
}

namespace {

static_assert(components::kMaximumFontChildDocuments ==
              components::SubDocumentCache::Limits{}.maximumDocuments);

struct FontRefreshTraversal {
  std::unordered_set<const DocumentState*> active;
  std::unordered_map<const DocumentState*, bool> refreshed;
  components::FontResourceGraphCache cache;
  explicit FontRefreshTraversal(components::FontResourceGraphCache::Stats& stats) : cache(&stats) {}
};

bool RefreshDocumentFonts(SVGDocument& document, FontRefreshTraversal& traversal);

bool UpdateChildFontSnapshot(SVGDocument& nested, components::ChildFontPaintDependencies& child,
                             FontRefreshTraversal& traversal) {
  const auto childAccess = nested.readAccess();
  const auto childHandle = nested.handle();
  auto collection = traversal.cache.collect(childHandle, child.target);
  auto rendered = traversal.cache.collect(childHandle, child.target,
                                          components::FontResourceGraph::Purpose::RenderedFrame);
  const uint64_t revision = nested.fontResourceRevision();
  // A child registry may serve several different referenced subtrees. Its global revision
  // alone does not make every host's pixels stale; compare the faces that this target used.
  const bool changed = child.fontDependencies != collection.dependencies ||
                       child.needsRender != collection.needsRender ||
                       child.resourceLimit != collection.resourceLimit ||
                       child.renderedFontDependencies != rendered.dependencies ||
                       child.renderedNeedsRender != rendered.needsRender ||
                       child.renderedResourceLimit != rendered.resourceLimit;
  child.renderedFontDependencies = std::move(rendered.dependencies);
  child.renderedNeedsRender = rendered.needsRender;
  child.renderedResourceLimit = rendered.resourceLimit;
  child.fontDependencies = std::move(collection.dependencies);
  child.fontResourceRevision = revision;
  child.needsRender = collection.needsRender;
  child.resourceLimit = collection.resourceLimit;
  return changed;
}

bool RefreshChildFontResource(components::ChildFontPaintDependencies& child,
                              FontRefreshTraversal& traversal) {
  const auto childHandle = child.document.lock();
  if (!childHandle || traversal.active.contains(childHandle.get()) ||
      (!traversal.refreshed.contains(childHandle.get()) &&
       traversal.refreshed.size() + traversal.active.size() >=
           components::kMaximumFontChildDocuments + 1)) {
    const bool changed = !child.resourceLimit;
    child.resourceLimit = true;
    return changed;
  }
  SVGDocument nested = SVGDocument::CreateFromHandle(childHandle);
  if (!traversal.refreshed.contains(childHandle.get())) {
    RefreshDocumentFonts(nested, traversal);
  }
  if (!traversal.refreshed.at(childHandle.get())) {
    return false;
  }
  return UpdateChildFontSnapshot(nested, child, traversal);
}

std::vector<Entity> RefreshChildFontResources(Registry& registry, FontRefreshTraversal& traversal) {
  std::vector<Entity> changedOwners;
  // Child documents persist in the source cache; a fresh facade must not hide their pending
  // layouts. Resolve each shared child once, then update every parent rendering host that uses it.
  for (auto view = registry.view<components::FontPaintDependenciesComponent>();
       const Entity host : view) {
    auto& paint = view.get<components::FontPaintDependenciesComponent>(host);
    bool hostChanged = false;
    for (auto& child : paint.children) {
      hostChanged |= RefreshChildFontResource(child, traversal);
    }
    if (hostChanged) {
      registry.get_or_emplace<components::DirtyFlagsComponent>(host).mark(
          components::DirtyFlagsComponent::Paint | components::DirtyFlagsComponent::Filter |
          components::DirtyFlagsComponent::RenderInstance);
      changedOwners.push_back(host);
    }
  }
  return changedOwners;
}

bool RefreshOwnFontResources(Registry& registry, std::vector<Entity>& changedOwners) {
  bool readinessChanged = false;
  auto* engine = registry.ctx().find<TextEngine>();
  if (!changedOwners.empty() || (engine && engine->needsFontResourceRefresh())) {
    if (engine && engine->needsFontResourceRefresh()) {
      const auto* manager = registry.ctx().find<FontManager>();
      const auto before = manager ? manager->faceDependencies() : std::vector<FontFaceDependency>();
      auto changed = engine->refreshFontResources();
      changedOwners.insert(changedOwners.end(), changed.begin(), changed.end());
      readinessChanged = manager && before != manager->faceDependencies();
    }
    components::InvalidateFontResourcePreparation(registry);
  }
  return readinessChanged;
}

bool RefreshDocumentFonts(SVGDocument& document, FontRefreshTraversal& traversal) {
  const auto handle = document.handle();
  if (traversal.refreshed.contains(handle.get())) {
    return traversal.refreshed.at(handle.get());
  }
  traversal.active.insert(handle.get());
  const auto access = document.writeAccess();
  Registry& registry = access.registry();
  traversal.cache.preserveBeforeRefresh(handle);
  std::vector<Entity> changedOwners = RefreshChildFontResources(registry, traversal);
  const bool readinessChanged = RefreshOwnFontResources(registry, changedOwners);
  traversal.cache.finishRefresh(handle, changedOwners);
  traversal.active.erase(handle.get());
  const bool changed = !changedOwners.empty() || readinessChanged;
  traversal.refreshed.emplace(handle.get(), changed);
  return changed;
}

bool HasChildFontResourceLimit(const Registry& registry) {
  for (const auto& [entity, paint] :
       registry.view<const components::FontPaintDependenciesComponent>().each()) {
    if (paint.resourceLimit || std::any_of(paint.children.begin(), paint.children.end(),
                                           [](const auto& child) { return child.resourceLimit; })) {
      return true;
    }
  }
  return false;
}

bool HasPendingChildFonts(const Registry& registry) {
  for (const auto& [entity, paint] :
       registry.view<const components::FontPaintDependenciesComponent>().each()) {
    if (paint.resourceLimit) {
      return true;
    }
    for (const auto& child : paint.children) {
      if (child.resourceLimit || child.needsRender || child.document.expired() ||
          std::any_of(child.fontDependencies.begin(), child.fontDependencies.end(),
                      [](const auto& face) { return face.state != FontFaceLoadState::Loaded; })) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

bool SVGDocument::refreshFontResources() {
  // The caller owns the idle adoption boundary. This does not publish staged global bytes and
  // must not run concurrently with main-document or preview rendering.
  const auto access = writeAccess();
  auto& stats = access.registry().ctx().emplace<components::FontResourceGraphCache::Stats>();
  stats = {};
  FontRefreshTraversal traversal(stats);
  return RefreshDocumentFonts(*this, traversal);
}

uint64_t SVGDocument::fontResourceRevision() const {
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const auto* manager = documentState_->registry().ctx().find<FontManager>();
  return manager ? manager->fontResourceRevision() : 0;
}

bool SVGDocument::fontResourcesExceeded() const {
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const auto* manager = documentState_->registry().ctx().find<FontManager>();
  const auto* work =
      documentState_->registry().ctx().find<components::FontResourceGraphCache::Stats>();
  return (manager && manager->fontDependenciesOverflowed()) || (work && work->resourceLimit) ||
         HasChildFontResourceLimit(documentState_->registry());
}

bool SVGDocument::hasUnresolvedFontResources() const {
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const auto* manager = documentState_->registry().ctx().find<FontManager>();
  return (manager && manager->hasUnresolvedDependencies()) ||
         HasPendingChildFonts(documentState_->registry());
}

namespace {

bool IsLiveFontTarget(const Registry& registry, Entity entity, uint32_t generation) {
  if (!registry.valid(entity) || !registry.all_of<components::ElementTypeComponent>(entity)) {
    return false;
  }
  const auto* lifetime = registry.try_get<components::NodeLifetimeComponent>(entity);
  return lifetime && lifetime->generation == generation &&
         lifetime->treeState == components::NodeLifetimeComponent::TreeState::Attached;
}

FontResourcePreflight ClassifyFontPreflight(components::FontResourceGraph::Collection collection) {
  using Status = FontResourcePreflight::Status;
  Status status = Status::Ready;
  if (collection.resourceLimit) {
    status = Status::ResourceLimit;
  } else if (collection.needsRender) {
    status = Status::NeedsRender;
  } else {
    for (const auto& dependency : collection.dependencies) {
      if (dependency.state == FontFaceLoadState::Failed) {
        status = Status::Unavailable;
        break;
      }
      if (dependency.state != FontFaceLoadState::Loaded) {
        status = Status::PendingFonts;
      }
    }
  }
  return {.status = status, .dependencies = std::move(collection.dependencies)};
}

FontResourcePreflight PrepareFontResourcesForTarget(Registry& registry, Entity target) {
  components::ScopedRenderInvalidationRestore restoreInvalidation(registry);
  auto* context = registry.ctx().find<components::RenderingContext>();
  if (!context) {
    context = &registry.ctx().emplace<components::RenderingContext>(registry);
  }
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  context->instantiateRenderTree(false, warnings);
  auto collection = components::FontResourceGraph(registry).collect(registry, target);
  if (!collection.resourceLimit) {
    if (auto* engine = registry.ctx().find<TextEngine>()) {
      for (const Entity root : collection.textRoots) {
        (void)engine->ensureComputedTextGeometryComponent(EntityHandle(registry, root));
      }
      collection = components::FontResourceGraph(registry).collect(registry, target);
    }
  }
  return ClassifyFontPreflight(std::move(collection));
}

}  // namespace

FontResourcePreflight SVGDocument::renderedFontResources() const {
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const Registry& registry = documentState_->registry();
  const Entity root = registry.ctx().get<components::SVGDocumentContext>().rootEntity;
  auto collection = components::FontResourceGraph(registry).collect(
      registry, root, components::FontResourceGraph::Purpose::RenderedFrame);
  const auto* scope = registry.ctx().find<components::RenderedFontResourceScope>();
  collection.needsRender |= !scope || !scope->complete || hasPendingRenderInvalidation();
  const auto* work = registry.ctx().find<components::FontResourceGraphCache::Stats>();
  collection.resourceLimit |= work && work->resourceLimit;
  return ClassifyFontPreflight(std::move(collection));
}

std::vector<FontFaceDependency> SVGDocument::renderedFontDependencies() const {
  return renderedFontResources().dependencies;
}

std::vector<FontFaceDependency> SVGDocument::fontDependenciesForElement(
    const SVGElement& element) const {
  if (element.handle_.unsafeRegistry() != &documentState_->registry()) {
    return {};
  }
  [[maybe_unused]] DocumentReadAccess access = readAccess();
  const Registry& registry = documentState_->registry();
  const Entity target = element.handle_.entity();
  if (!IsLiveFontTarget(registry, target, element.handle_.generation())) {
    return {};
  }
  return components::FontResourceGraph(registry).collect(registry, target).dependencies;
}

FontResourcePreflight SVGDocument::preflightFontResourcesForElement(const SVGElement& element) {
  using Status = FontResourcePreflight::Status;
  if (element.handle_.unsafeRegistry() != &documentState_->registry()) {
    return {.status = Status::InvalidTarget};
  }
  const Entity target = element.handle_.entity();
  const uint32_t generation = element.handle_.generation();
  {
    [[maybe_unused]] DocumentReadAccess targetAccess = element.handle_.readAccess();
    if (!IsLiveFontTarget(documentState_->registry(), target, generation)) {
      return {.status = Status::InvalidTarget};
    }
  }
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  Registry& registry = documentState_->registry();
  if (!IsLiveFontTarget(registry, target, generation)) {
    return {.status = Status::InvalidTarget};
  }
  if (const auto* state = registry.ctx().find<components::RenderTreeState>();
      state && state->hasBeenBuilt &&
      (state->hasUnrenderedChanges || state->needsFullRebuild || state->needsFullStyleRecompute ||
       state->needsInstanceRebuild ||
       !registry.view<const components::DirtyFlagsComponent>().empty())) {
    return {.status = Status::NeedsRender};
  }

  return PrepareFontResourcesForTarget(registry, target);
}

namespace {

/// The number of ancestors of \p handle up to and including \p ancestor, or `std::nullopt` if
/// \p handle is not below it.
std::optional<int> AncestorCount(EntityHandle handle, EntityHandle ancestor) {
  const Registry& registry = *handle.registry();
  int count = 0;
  for (Entity parent = handle.get<donner::components::TreeComponent>().parent();
       parent != entt::null;
       parent = registry.get<donner::components::TreeComponent>(parent).parent()) {
    ++count;
    if (parent == ancestor.entity()) {
      return count;
    }
  }
  return std::nullopt;
}

bool HasSourceLocation(EntityHandle handle) {
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(handle);
  return node && node->getNodeLocation().has_value();
}

/// Whether \p element is \p ancestor or inside it.
bool IsSameOrInside(const SVGElement& element, const SVGElement& ancestor) {
  return element == ancestor ||
         AncestorCount(element.unsafeEntityHandle(), ancestor.unsafeEntityHandle());
}

/// Why \p element cannot become a child of \p parent before \p reference, or null if it can.
const char* InsertionError(const SVGElement& parent, const SVGElement& element,
                           const std::optional<SVGElement>& reference) {
  const Registry* registry = parent.unsafeEntityHandle().registry();
  if (!element.belongsToRegistry(registry)) {
    return "Cannot insert an element from another document";
  }
  if (IsSameOrInside(parent, element)) {
    return "Cannot move a node into its descendant";
  }
  if (reference &&
      (!reference->belongsToRegistry(registry) || reference->parentElement() != parent)) {
    return "Cannot insert before an element that is not a child of the parent";
  }
  return nullptr;
}

/// The elements of the subtree of \p root, which is at \p rootDepth, that have no SVG type, in
/// document order. Elements deeper than \p maximumDepth are left out.
std::vector<xml::XMLNode> CollectUntypedElements(EntityHandle root, int rootDepth,
                                                 int maximumDepth) {
  Registry& registry = *root.registry();
  const Registry& constRegistry = registry;
  std::vector<xml::XMLNode> untypedElements;
  std::vector<std::pair<Entity, int>> pending{{root.entity(), rootDepth}};
  while (!pending.empty()) {
    const auto [entity, depth] = pending.back();
    pending.pop_back();
    if (depth > maximumDepth) {
      continue;
    }

    const auto& tree = constRegistry.get<donner::components::TreeComponent>(entity);
    for (Entity child = tree.lastChild(); child != entt::null;
         child = constRegistry.get<donner::components::TreeComponent>(child).previousSibling()) {
      pending.emplace_back(child, depth + 1);
    }

    if (!constRegistry.all_of<components::ElementTypeComponent>(entity)) {
      if (std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
          node && node->type() == xml::XMLNode::Type::Element) {
        untypedElements.push_back(*node);
      }
    }
  }
  return untypedElements;
}

}  // namespace

bool SVGDocument::IsInSource(EntityHandle handle) {
  return HasSourceLocation(handle);
}

xml::ApplySourceEditResult SVGDocument::setElementAttribute(const SVGElement& element,
                                                            const xml::XMLQualifiedNameRef& name,
                                                            std::string_view value) {
  return setElementAttributeImpl(element, name, value, /*markSettledTransformPaint=*/true);
}

xml::ApplySourceEditResult SVGDocument::setElementAttributeImpl(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name, std::string_view value,
    bool markSettledTransformPaint) {
  DocumentMutationBatch mutation(*documentState_, /*commitOnScopeExit=*/false);
  xml::ApplySourceEditResult result;
  if (HasTreeObserver(documentState_->registry())) {
    if (IsInSource(element.handle_)) {
      if (std::optional<ParseDiagnostic> refusal =
              CheckAttributePayloadBudget(element, name, value)) {
        result.applied = false;
        result.diagnostic = std::move(refusal);
        return result;
      }
    }
    std::vector<donner::components::TreeChange> group{donner::components::TreeChange::SetAttribute(
        element.handle_.resolve(), name, RcString(value))};
    if (const Expected<void, DomError> ok =
            donner::components::ExecuteTreeChanges(documentState_->registry(), group);
        !ok.has_value()) {
      result.applied = false;
      result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
      return result;
    }
    result.applied = true;
    return result;
  }

  const bool isAttached = IsEntityAttachedToDocumentRoot(
      documentState_->registry(),
      documentState_->registry().ctx().get<components::SVGDocumentContext>().rootEntity,
      element.handle_.entity());
  if (isAttached) {
    if (std::optional<ParseDiagnostic> refusal =
            CheckAttributePayloadBudget(element, name, value)) {
      result.applied = false;
      result.diagnostic = std::move(refusal);
      return result;
    }
  }

  SVGElement mutableElement(element.handle_);
  result.diagnostic = setAttributeLikeParse(
      mutableElement, name, value, /*reportTypedDiagnostic=*/true, markSettledTransformPaint);
  if (isAttached) {
    SyncAttributeBudgetForEntity(element.handle_.resolve());
  }
  if (IsNamespaceDeclaration(name)) {
    xml::XMLDocument xmlDoc = xmlDocument();
    const xml::XMLNode node = EnsureXMLSubtreeForSVGElement(xmlDoc, mutableElement);
    reconcileNamespaceMutation(node, name);
  }
  result.applied = true;
  return result;
}

xml::ApplySourceEditResult SVGDocument::removeElementAttribute(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name) {
  DocumentMutationBatch mutation(*documentState_, /*commitOnScopeExit=*/false);
  xml::ApplySourceEditResult result;
  if (HasTreeObserver(documentState_->registry())) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::RemoveAttribute(element.handle_.resolve(), name)};
    if (const Expected<void, DomError> ok =
            donner::components::ExecuteTreeChanges(documentState_->registry(), group);
        !ok.has_value()) {
      result.applied = false;
      result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
      return result;
    }
    result.applied = true;
    return result;
  }

  SVGElement mutableElement(element.handle_);
  mutableElement.removeAttributeFromXMLMutation(name);
  result.diagnostic = ApplyEditedTypedAttribute(mutableElement, name);
  SyncAttributeBudgetForEntity(element.handle_.resolve());
  if (IsNamespaceDeclaration(name)) {
    xml::XMLDocument xmlDoc = xmlDocument();
    const xml::XMLNode node = EnsureXMLSubtreeForSVGElement(xmlDoc, mutableElement);
    reconcileNamespaceMutation(node, name);
  }
  result.applied = true;
  return result;
}

xml::ApplySourceEditResult SVGDocument::insertElement(const SVGElement& parent,
                                                      const SVGElement& element,
                                                      std::optional<SVGElement> referenceElement) {
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  if (referenceElement == element) {
    return result;
  }
  if (const char* error = InsertionError(parent, element, referenceElement)) {
    result.diagnostic = ParseDiagnostic::Error(error, FallbackRange());
    return result;
  }

  const std::optional<SVGElement> oldParent = element.parentElement();
  xml::XMLDocument document = xmlDocument();
  {
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    (void)EnsureXMLSubtreeForSVGElement(document, element);
    if (HasTreeObserver(documentState_->registry())) {
      std::vector<donner::components::TreeChange> group{donner::components::TreeChange::InsertNode(
          parent.handle_.resolve(), element.handle_.resolve(),
          referenceElement ? referenceElement->handle_.resolve() : EntityHandle())};
      if (const Expected<void, DomError> ok =
              donner::components::ExecuteTreeChanges(documentState_->registry(), group);
          !ok.has_value()) {
        result.applied = false;
        result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
        return result;
      }
    } else {
      components::TreeMutation::InsertBefore(
          parent.handle_, element.handle_,
          referenceElement ? referenceElement->handle_ : EntityHandle());
    }
    if (const std::optional<xml::XMLNode> insertedNode =
            xml::XMLNode::TryCast(element.unsafeEntityHandle())) {
      result.diagnostic =
          reprojectXMLSubtreeNonIncremental(*insertedNode, /*contentsReparsed=*/true);
    }
    result.applied = true;
  }
  components::NodeLifetimeCollector::Collect(documentState_->registry());

  if (result.applied) {
    if (oldParent.has_value() && *oldParent != parent) {
      MarkChildRemoved(oldParent->unsafeEntityHandle());
    }
    MarkChildInserted(parent.unsafeEntityHandle(), element.unsafeEntityHandle());
  }
  return result;
}

xml::ApplySourceEditResult SVGDocument::removeElement(const SVGElement& element) {
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  if (element == svgElement()) {
    result.diagnostic =
        ParseDiagnostic::Error("Cannot remove the document root element", FallbackRange());
    return result;
  }

  const std::optional<SVGElement> parent = element.parentElement();
  if (HasTreeObserver(documentState_->registry()) && parent.has_value()) {
    std::vector<donner::components::TreeChange> group{donner::components::TreeChange::RemoveNode(
        parent->handle_.resolve(), element.handle_.resolve())};
    if (const Expected<void, DomError> ok =
            donner::components::ExecuteTreeChanges(documentState_->registry(), group);
        !ok.has_value()) {
      result.applied = false;
      result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
      return result;
    }
    MarkChildRemoved(parent->unsafeEntityHandle());
    result.applied = true;
    return result;
  }

  if (parent.has_value()) {
    MarkChildRemoved(parent->unsafeEntityHandle());
  }
  components::TreeMutation::Remove(element.handle_);
  result.applied = true;
  return result;
}

namespace {

bool IsAttachedWithoutSelectedAncestor(const Registry& registry, Entity entity, Entity rootEntity,
                                       const std::unordered_set<Entity>& entities) {
  Entity current = registry.get<donner::components::TreeComponent>(entity).parent();
  while (current != entt::null) {
    if (entities.contains(current)) {
      return false;
    }
    if (current == rootEntity) {
      return true;
    }
    current = registry.get<donner::components::TreeComponent>(current).parent();
  }
  return false;
}

std::vector<SVGElement> FilterTopLevelRemovableElements(const Registry& reg, const SVGElement& root,
                                                        std::span<const SVGElement> elements) {
  std::vector<SVGElement> candidates;
  candidates.reserve(elements.size());
  std::unordered_set<Entity> candidateEntities;
  candidateEntities.reserve(elements.size());
  for (const SVGElement& element : elements) {
    if (!element.belongsToRegistry(&reg)) {
      continue;
    }
    const EntityHandle handle = element.unsafeEntityHandle();
    if (!handle.valid() || element == root ||
        reg.get<donner::components::TreeComponent>(handle.entity()).parent() == entt::null) {
      continue;
    }
    if (candidateEntities.insert(handle.entity()).second) {
      candidates.push_back(element);
    }
  }

  std::vector<SVGElement> surviving;
  surviving.reserve(candidates.size());
  const Entity rootEntity = root.unsafeEntityHandle().entity();
  for (const SVGElement& element : candidates) {
    if (IsAttachedWithoutSelectedAncestor(reg, element.unsafeEntityHandle().entity(), rootEntity,
                                          candidateEntities)) {
      surviving.push_back(element);
    }
  }
  return surviving;
}

std::vector<EntityHandle> CollectUniqueParents(std::span<const SVGElement> elements) {
  std::vector<EntityHandle> parents;
  std::unordered_set<Entity> seen;
  for (const SVGElement& element : elements) {
    if (std::optional<SVGElement> parent = element.parentElement();
        parent.has_value() && seen.insert(parent->unsafeEntityHandle().entity()).second) {
      parents.push_back(parent->unsafeEntityHandle());
    }
  }
  return parents;
}

void MarkAffectedParentsRemoved(std::span<const EntityHandle> parents) {
  for (EntityHandle parent : parents) {
    if (parent.valid()) {
      MarkChildRemoved(parent);
    }
  }
}

/**
 * Project the direct contents of \p node.
 *
 * @param handle Entity of \p node.
 * @param node XML element to project.
 * @param textChanged False to keep the text that an element already has. The tree does not hold the
 *   text of a parsed element, so the text can only be read again after a reparse.
 */
std::optional<ParseDiagnostic> ProjectTextAndStyleContents(
    EntityHandle handle, const xml::XMLNode& node, bool textChanged,
    std::span<const xml::XMLSourceDelta> deltas = {}) {
  if (textChanged) {
    if (std::optional<ParseDiagnostic> diagnostic = ProjectTextContents(handle, node)) {
      return diagnostic;
    }
  }
  bool narrowed = false;
  if (std::optional<ParseDiagnostic> diagnostic =
          ProjectStyleContents(handle, node, deltas, &narrowed)) {
    return diagnostic;
  }
  if (!narrowed && handle.all_of<components::StylesheetComponent>()) {
    MarkStylesheetChanged(handle);
  }
  return std::nullopt;
}

}  // namespace

xml::ApplySourceEditResult SVGDocument::removeElements(std::span<const SVGElement> elements) {
  DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  if (elements.empty()) {
    return result;
  }

  const std::vector<SVGElement> surviving =
      FilterTopLevelRemovableElements(access.registry(), svgElement(), elements);
  if (surviving.empty()) {
    return result;
  }

  const std::vector<EntityHandle> affectedParents = CollectUniqueParents(surviving);
  if (HasTreeObserver(access.registry())) {
    std::vector<donner::components::TreeChange> group;
    group.reserve(surviving.size());
    for (const SVGElement& element : surviving) {
      if (const std::optional<SVGElement> parent = element.parentElement()) {
        group.push_back(donner::components::TreeChange::RemoveNode(parent->handle_.resolve(),
                                                                   element.handle_.resolve()));
      }
    }
    if (const Expected<void, DomError> ok =
            donner::components::ExecuteTreeChanges(access.registry(), group);
        !ok.has_value()) {
      result.applied = false;
      result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
      return result;
    }
    MarkAffectedParentsRemoved(affectedParents);
    result.applied = true;
    return result;
  }

  MarkAffectedParentsRemoved(affectedParents);
  for (const SVGElement& element : surviving) {
    components::TreeMutation::Remove(element.handle_);
  }
  result.applied = true;
  return result;
}

xml::ApplySourceEditResult SVGDocument::setElementTextContent(const SVGElement& element,
                                                              std::string_view text) {
  DocumentMutationBatch mutation(*documentState_);
  xml::ApplySourceEditResult result;
  SVGElement mutableElement(element.handle_);
  if (const Expected<void, DomError> ok = mutableElement.setTextContent(text); !ok.has_value()) {
    result.applied = false;
    result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
    return result;
  }
  result.applied = true;
  mutation.access().bumpMutationRevision();
  return result;
}

std::optional<SVGElement> SVGDocument::resolveFragment(const RcString& href) const {
  const auto access = readAccess();
  Registry& registry = access.registry();
  if (const auto resolved = Reference(href).resolve(registry)) {
    return SVGElement(resolved->handle);
  }
  return std::nullopt;
}

std::optional<SVGElement> SVGDocument::querySelector(std::string_view str) {
  return tryQuerySelector(str).value_or(std::nullopt);
}

Expected<std::optional<SVGElement>, DomError> SVGDocument::tryQuerySelector(std::string_view str) {
  return details::SearchWithSelector(str, [this](const css::Selector& selector,
                                                 css::SelectorTraversalBudget& budget) {
    DocumentReadAccess access = documentState_->read();
    Registry& registry = access.registry();
    EntityHandle root(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity);
    return details::QuerySelectorSearch(selector, root, budget);
  });
}

std::vector<SVGElement> SVGDocument::querySelectorAll(std::string_view str) {
  return tryQuerySelectorAll(str).value_or(std::vector<SVGElement>());
}

Expected<std::vector<SVGElement>, DomError> SVGDocument::tryQuerySelectorAll(std::string_view str) {
  return details::SearchWithSelector(str, [this](const css::Selector& selector,
                                                 css::SelectorTraversalBudget& budget) {
    DocumentReadAccess access = documentState_->read();
    Registry& registry = access.registry();
    EntityHandle root(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity);
    return details::QuerySelectorAllSearch(selector, root, budget);
  });
}

std::optional<SVGElement> SVGDocument::getElementById(std::string_view id) const {
  const DocumentReadAccess access = readAccess();
  Registry& registry = access.registry();
  EntityHandle root(registry, registry.ctx().get<components::SVGDocumentContext>().rootEntity);
  return details::FindElementById(id, root);
}

xml::XMLDocument SVGDocument::xmlDocument() const {
  return xml::internal::EnsureXMLDocumentFromRegistry(documentState_->sharedRegistry());
}

std::optional<ParseDiagnostic> SVGDocument::reparseDescriptiveText(const xml::XMLNode& node) {
  if (!CanReparseDescriptiveText(node)) {
    return std::nullopt;
  }
  return documentState_->registry()
      .ctx()
      .get<components::SVGDocumentContext>()
      .parseEditedElementContents(ObserverSourceText(documentState_->registry()),
                                  SVGElement(node.entityHandle()), node);
}

std::optional<ParseDiagnostic> SVGDocument::setAttributeLikeParse(
    SVGElement& element, const xml::XMLQualifiedNameRef& name, std::string_view value,
    bool reportTypedDiagnostic, bool markSettledTransformPaint) {
  DocumentMutationBatch batch(*documentState_, /*commitOnScopeExit=*/false);
  bool consumedAsPresentationAttribute = false;
  std::optional<ParseDiagnostic> diagnostic = element.setAttributeFromXMLMutation(
      name, value, &consumedAsPresentationAttribute, markSettledTransformPaint);
  if (!consumedAsPresentationAttribute) {
    std::optional<ParseDiagnostic> typedDiagnostic = ApplyEditedTypedAttribute(element, name);
    if (reportTypedDiagnostic && !diagnostic.has_value()) {
      diagnostic = std::move(typedDiagnostic);
    }
  }
  return diagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLAttributes(const xml::XMLNode& node,
                                                                 bool builtTypedElement) {
  const EntityHandle handle = node.entityHandle();
  SVGElement element(handle);
  const auto& parseBuiltElement =
      handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
  const std::string_view src = ObserverSourceText(*handle.registry());
  std::optional<ParseDiagnostic> firstDiagnostic;
  if (builtTypedElement && parseBuiltElement) {
    firstDiagnostic = parseBuiltElement(src, element, node);
  }

  for (const xml::XMLQualifiedNameRef& attributeName : node.attributes()) {
    std::optional<RcString> value = node.getAttribute(attributeName);
    if (!value.has_value()) {
      continue;
    }

    if (std::optional<ParseDiagnostic> diagnostic =
            setAttributeLikeParse(element, attributeName, *value,
                                  /*reportTypedDiagnostic=*/false)) {
      diagnostic->range = AttributeRange(src, node, attributeName);
      if (!firstDiagnostic) {
        firstDiagnostic = std::move(diagnostic);
      }
    }
  }
  return firstDiagnostic;
}

void SVGDocument::applyDirectXMLChange(const std::function<void()>& change,
                                       EntityHandle insertedNode) {
  [[maybe_unused]] DocumentWriteAccess access = documentState_->write();
  change();
  if (insertedNode.valid()) {
    buildInsertedXMLElements(insertedNode);
  }
}

void SVGDocument::buildInsertedXMLElements(EntityHandle handle) {
  const auto* xmlContext = registry().ctx().find<xml::components::XMLDocumentContext>();
  if (xmlContext == nullptr || !handle.valid()) {
    return;
  }
  const std::optional<int> insertedDepth = AncestorCount(handle, rootEntityHandle());
  if (!insertedDepth) {
    return;
  }

  const std::vector<xml::XMLNode> untypedElements =
      CollectUntypedElements(handle, *insertedDepth + 1, xmlContext->maximumSourceEditTreeDepth);
  if (untypedElements.empty()) {
    return;
  }
  for (const xml::XMLNode& node : untypedElements) {
    buildXMLElement(node);
  }
  MarkSubtreeReplaced(handle);
}

void SVGDocument::buildXMLElement(const xml::XMLNode& node) {
  const EntityHandle handle = node.entityHandle();
  const ProjectedElement projected = EnsureProjectedElementComponents(handle, node);
  const bool attributesFit = !ReserveProjectedAttributes(handle, node).has_value();
  if (attributesFit) {
    SVGElement element(handle);
    for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
      if (const std::optional<RcString> value = node.getAttribute(name)) {
        (void)ApplyLoadedCommonAttribute(element, name, *value, nullptr);
      }
    }
    // The parser also sets what depends on the element type. It stops at an error, so it is last.
    const auto& parseBuiltElement =
        handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
    if (projected.builtTypedElement && parseBuiltElement) {
      (void)parseBuiltElement(ObserverSourceText(*handle.registry()), element, node);
    }
  }
  if (!attributesFit || ProjectTextContents(handle, node) || ParseNewStyleContents(handle, node)) {
    components::RejectSelectorContentProjection(handle);
  } else {
    components::CompleteSelectorContentProjection(handle, /*contentsReparsed=*/true);
  }
}

namespace internal {

std::optional<ParseDiagnostic> ProjectXMLSubtree(SVGDocument& document, const xml::XMLNode& node,
                                                 bool contentsReparsed,
                                                 std::span<const xml::XMLSourceDelta> deltas) {
  return document.projectXMLSubtree(node, contentsReparsed, deltas);
}

void UpgradeSvgTreeModelHooksForLiveEditing(Registry& registry) {
  SVGDocument::upgradeTreeModelHooksForLiveEditing(registry);
}

void SyncPrologXmlStylesheets(SVGDocument& document) {
  SyncDocumentPrologXmlStylesheets(document.xmlDocument().root(), document.rootEntityHandle());
}

}  // namespace internal

void SVGDocument::upgradeTreeModelHooksForLiveEditing(Registry& registry) {
  auto* treeMutations = registry.ctx().find<donner::components::TreeMutationContext>();
  const auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
  if (treeMutations == nullptr || docCtx == nullptr) {
    return;
  }
  InstallTreeModelHooks(
      *treeMutations, docCtx->documentState_,
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name, std::string_view value,
          bool* consumed, bool markSettledTransformPaint) {
        SVGElement element(handle);
        if (std::optional<ParseDiagnostic> diag = element.setAttributeFromXMLMutation(
                name, value, consumed, markSettledTransformPaint)) {
          auto* ctx = handle.registry()->ctx().find<components::SVGDocumentContext>();
          if (ctx != nullptr && !ctx->lastModelHookDiagnostic.has_value()) {
            ctx->lastModelHookDiagnostic = std::move(diag);
          }
        }
      },
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGElement element(handle);
        element.removeAttributeFromXMLMutation(name);
      },
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGElement element(handle);
        if (std::optional<ParseDiagnostic> diag = ApplyEditedTypedAttribute(element, name)) {
          auto* ctx = handle.registry()->ctx().find<components::SVGDocumentContext>();
          if (ctx != nullptr && !ctx->lastModelHookDiagnostic.has_value()) {
            ctx->lastModelHookDiagnostic = std::move(diag);
          }
        }
      },
      +[](SVGDocumentHandle state, EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGDocument doc(std::move(state));
        xml::XMLDocument xmlDoc = doc.xmlDocument();
        const xml::XMLNode node = EnsureXMLSubtreeForSVGElement(xmlDoc, SVGElement(handle));
        doc.reconcileNamespaceMutation(node, name);
      });
}

void SVGDocument::ensureTreeModelHooks(Registry& registry) {
  auto* treeMutations = registry.ctx().find<donner::components::TreeMutationContext>();
  if (treeMutations == nullptr || treeMutations->modelHooks.applyAttribute) {
    return;
  }
  const auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
  if (docCtx == nullptr) {
    return;
  }
  InstallTreeModelHooks(
      *treeMutations, docCtx->documentState_,
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name, std::string_view value,
          bool* consumed, bool) {
        SVGElement element(handle);
        (void)ApplyLoadedCommonAttribute(element, name, value, consumed);
      },
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGElement element(handle);
        RemoveLoadedCommonAttribute(element, name);
      },
      +[](EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGElement element(handle);
        (void)ApplyEditedTypedAttribute(element, name);
      },
      +[](SVGDocumentHandle state, EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
        SVGDocument doc(std::move(state));
        xml::XMLDocument xmlDoc = doc.xmlDocument();
        const xml::XMLNode node = EnsureXMLSubtreeForSVGElement(xmlDoc, SVGElement(handle));
        doc.reconcileNamespaceMutation(node, name);
      });
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLSubtree(
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas) {
  if (node.type() == xml::XMLNode::Type::ProcessingInstruction) {
    SyncPrologXmlStylesheet(node, rootEntityHandle());
    return std::nullopt;
  }
  if (node.type() == xml::XMLNode::Type::Document) {
    SyncDocumentPrologXmlStylesheets(node, rootEntityHandle());
    const auto rootXml = xml::XMLNode::TryCast(rootEntityHandle());
    return rootXml ? projectXMLSubtree(*rootXml, contentsReparsed, deltas) : std::nullopt;
  }
  std::optional<ParseDiagnostic> diagnostic =
      projectXMLSubtreeContents(node, contentsReparsed, deltas);
  if (diagnostic && contentsReparsed && node.type() == xml::XMLNode::Type::Element) {
    components::RejectSelectorContentProjection(node.entityHandle());
  }
  return diagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLNodeTextAndStyle(
    EntityHandle handle, const xml::XMLNode& node, bool builtTypedElement, bool contentsReparsed,
    std::span<const xml::XMLSourceDelta> deltas) {
  const bool reparseText = builtTypedElement || contentsReparsed;
  if (!builtTypedElement && contentsReparsed) {
    if (auto diag = reparseDescriptiveText(node)) {
      ResetOverLimitDescriptiveComponent(handle, diag->reason);
      return diag;
    }
  }
  return ProjectTextAndStyleContents(handle, node, reparseText, deltas);
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLSubtreeContents(
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }

  const EntityHandle handle = node.entityHandle();
  const bool isNewElement = !handle.all_of<components::ElementTypeComponent>();
  const ProjectedElement projected = EnsureProjectedElementComponents(handle, node);
  std::optional<ParseDiagnostic> attributeDiagnostic;
  std::optional<ParseDiagnostic> contentDiagnostic;
  const bool updateAttributes = isNewElement || projected.builtTypedElement || !contentsReparsed;
  if (updateAttributes) {
    contentDiagnostic = ReserveProjectedAttributes(handle, node);
  }
  if (!contentDiagnostic) {
    if (updateAttributes) {
      attributeDiagnostic = projectXMLAttributes(node, projected.builtTypedElement);
    }
    contentDiagnostic = projectXMLNodeTextAndStyle(handle, node, projected.builtTypedElement,
                                                   contentsReparsed, deltas);
  }
  if (contentDiagnostic) {
    if (contentsReparsed) {
      components::RejectSelectorContentProjection(handle);
    }
    return attributeDiagnostic ? attributeDiagnostic : contentDiagnostic;
  }

  components::CompleteSelectorContentProjection(handle, contentsReparsed);
  std::optional<ParseDiagnostic> childDiagnostic =
      projectXMLChildren(node, contentsReparsed, deltas);
  return attributeDiagnostic ? attributeDiagnostic : childDiagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLChildren(
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas) {
  std::optional<ParseDiagnostic> firstDiagnostic;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (std::optional<ParseDiagnostic> diagnostic =
            projectXMLSubtree(*child, contentsReparsed, deltas);
        diagnostic && !firstDiagnostic) {
      firstDiagnostic = std::move(diagnostic);
    }
  }
  return firstDiagnostic;
}

namespace {

std::optional<ParseDiagnostic> ProjectTextAndNewStyleNonIncremental(EntityHandle handle,
                                                                    const xml::XMLNode& node,
                                                                    bool reparseText) {
  if (reparseText) {
    if (auto diag = ProjectTextContents(handle, node)) {
      return diag;
    }
  }
  if (auto diag = ParseNewStyleContents(handle, node)) {
    return diag;
  }
  if (handle.all_of<components::StylesheetComponent>()) {
    MarkStylesheetChanged(handle);
  }
  return std::nullopt;
}

}  // namespace

void SVGDocument::reconcileNamespaceMutation(const xml::XMLNode& node,
                                             const xml::XMLQualifiedNameRef& name) {
  UpdateNamespaceMembership(node);
  MarkSubtreeReplaced(node.entityHandle());
  (void)reprojectXMLSubtreeNonIncremental(node, /*contentsReparsed=*/false);
  if (name.namespacePrefix == "xmlns") {
    ReconcileSubtreeNamespaceHrefs(node, name.name);
  }
}

std::optional<ParseDiagnostic> SVGDocument::reprojectAttributesNonIncremental(
    const xml::XMLNode& node, bool builtTypedElement) {
  const EntityHandle handle = node.entityHandle();
  SVGElement element(handle);
  const auto& parseBuiltElement =
      handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
  const std::string_view src = ObserverSourceText(*handle.registry());
  std::optional<ParseDiagnostic> firstDiagnostic;
  if (builtTypedElement && parseBuiltElement) {
    firstDiagnostic = parseBuiltElement(src, element, node);
  }
  for (const xml::XMLQualifiedNameRef& attributeName : node.attributes()) {
    const std::optional<RcString> value = node.getAttribute(attributeName);
    if (!value.has_value()) {
      continue;
    }
    bool consumed = false;
    std::optional<ParseDiagnostic> diag =
        ApplyLoadedCommonAttribute(element, attributeName, *value, &consumed);
    if (!consumed) {
      (void)ApplyEditedTypedAttribute(element, attributeName);
    }
    if (diag.has_value() && !firstDiagnostic.has_value()) {
      diag->range = AttributeRange(src, node, attributeName);
      firstDiagnostic = std::move(diag);
    }
  }
  return firstDiagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::reprojectXMLSubtreeNonIncremental(
    const xml::XMLNode& node, bool contentsReparsed) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }
  const EntityHandle handle = node.entityHandle();
  const bool isNewElement = !handle.all_of<components::ElementTypeComponent>();
  const ProjectedElement projected = EnsureProjectedElementComponents(handle, node);
  const bool updateAttributes = isNewElement || projected.builtTypedElement || !contentsReparsed;
  std::optional<ParseDiagnostic> contentDiagnostic =
      updateAttributes ? ReserveProjectedAttributes(handle, node) : std::nullopt;
  std::optional<ParseDiagnostic> attributeDiagnostic;
  if (!contentDiagnostic) {
    if (updateAttributes) {
      attributeDiagnostic = reprojectAttributesNonIncremental(node, projected.builtTypedElement);
    }
    contentDiagnostic = ProjectTextAndNewStyleNonIncremental(
        handle, node, projected.builtTypedElement || contentsReparsed);
  }
  if (contentDiagnostic) {
    if (contentsReparsed) {
      components::RejectSelectorContentProjection(handle);
    }
    return attributeDiagnostic ? attributeDiagnostic : contentDiagnostic;
  }
  components::CompleteSelectorContentProjection(handle, contentsReparsed);
  return reprojectXMLChildrenNonIncremental(node, contentsReparsed, std::move(attributeDiagnostic));
}

std::optional<ParseDiagnostic> SVGDocument::reprojectXMLChildrenNonIncremental(
    const xml::XMLNode& node, bool contentsReparsed,
    std::optional<ParseDiagnostic> firstDiagnostic) {
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (auto diag = reprojectXMLSubtreeNonIncremental(*child, contentsReparsed);
        diag && !firstDiagnostic) {
      firstDiagnostic = std::move(diag);
    }
  }
  return firstDiagnostic;
}

}  // namespace donner::svg
