#include "donner/svg/SVGDocument.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "donner/base/Utils.h"
#include "donner/base/element/ElementTraversalGenerators.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/DocumentFocus.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/ElementAttributeApply.h"
#include "donner/svg/ElementAttributeEdit.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/FilterElements.h"
#include "donner/svg/InsertedSvgNames.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGQuerySelector.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/UseReference.h"
#include "donner/svg/components/AttributePayload.h"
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
#include "donner/svg/components/events/EventListeners.h"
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
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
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
#include "donner/svg/renderer/AnimationPresentation.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/resources/UrlReference.h"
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

std::optional<components::StyleComponent> TryBuildStyleCandidate(EntityHandle handle,
                                                                 std::string_view attrName,
                                                                 std::string_view newValue) {
  if (attrName == "transform") {
    // INVARIANT: Build no candidate for `transform`. Its value is in TransformComponent, which this
    // copy of the style does not have.
    return std::nullopt;
  }
  components::StyleComponent candidate;
  if (const auto* existing = handle.try_get<components::StyleComponent>()) {
    candidate = *existing;
  }
  if (attrName == "style") {
    return candidate.setStyle(newValue) ? std::optional(std::move(candidate)) : std::nullopt;
  }
  // INVARIANT: Pass an empty handle, or this check changes the components of the element.
  auto res = candidate.trySetPresentationAttribute(EntityHandle(), attrName, newValue);
  return (!res.hasError() && res.result()) ? std::optional(std::move(candidate)) : std::nullopt;
}

std::optional<std::size_t> ProspectiveStylePayloadBytes(EntityHandle handle,
                                                        const xml::XMLQualifiedNameRef& name,
                                                        std::optional<std::string_view> newValue) {
  if (!name.namespacePrefix.empty() || !newValue.has_value()) {
    return std::nullopt;
  }
  if (name.name != "style" && !PropertyRegistry::isPresentationAttributeName(name.name)) {
    return std::nullopt;
  }
  const std::optional<components::StyleComponent> candidate =
      TryBuildStyleCandidate(handle, name.name, *newValue);
  if (!candidate.has_value()) {
    return std::nullopt;
  }
  return candidate->complexPropertyBytes();
}

std::optional<ParseDiagnostic> CheckAttributePayloadBudget(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name,
    std::optional<std::string_view> newValue) {
  const std::optional<std::size_t> prospectiveBytes =
      components::AttributePayloadBytes(element.entityHandle(), name, newValue);
  auto& budget =
      element.unsafeEntityHandle().registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const Entity entity = element.unsafeEntityHandle().entity();
  const std::optional<std::size_t> complexStyleBytes =
      ProspectiveStylePayloadBytes(element.entityHandle(), name, newValue);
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
      prospectiveBytes.has_value() &&
      budget.canReserve(entity, *prospectiveBytes,
                        components::ParsedPayloadResourceBudget::Category::Attribute);
  if (!attrFits) {
    budget.recordRejection();
    return ParseDiagnostic::Error("Attributes exceed the document parsed-payload budget",
                                  FallbackRange());
  }
  return std::nullopt;
}

/// Like \ref CheckAttributePayloadBudget, for a removed or new element. Its attribute text is
/// reserved when it is inserted, so only the values whose parsed form is reserved can be refused.
std::optional<ParseDiagnostic> CheckStylePayloadBudget(const SVGElement& element,
                                                       const xml::XMLQualifiedNameRef& name,
                                                       std::string_view newValue) {
  if (name != xml::XMLQualifiedNameRef("style") && name != xml::XMLQualifiedNameRef("mask")) {
    return std::nullopt;
  }
  const EntityHandle handle = element.entityHandle();
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> styleBytes =
      ProspectiveStylePayloadBytes(handle, name, newValue);
  if (!styleBytes ||
      FitsCombinedAttributeAndStylePayload(budget, handle.entity(), std::nullopt, *styleBytes)) {
    return std::nullopt;
  }
  budget.recordRejection();
  return ParseDiagnostic::Error("Style attribute exceeds the document parsed-payload budget",
                                FallbackRange());
}

/// The result of an attribute edit that was refused before it changed anything.
xml::ApplySourceEditResult RefusedAttributeEdit(ParseDiagnostic diagnostic) {
  xml::ApplySourceEditResult result;
  result.diagnostic = std::move(diagnostic);
  return result;
}

/// Reserve the bytes of the attributes of \p node before their values are set.
std::optional<ParseDiagnostic> ReserveProjectedAttributes(const xml::XMLNode& node) {
  if (components::ReserveAttributes(node.entityHandle())) {
    return std::nullopt;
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
  return ctx != nullptr && ctx->hasObserver();
}

/// The source text of a document, or an empty text without an observer. The text stays valid while
/// this object exists, also if the owner of the observer releases it.
class ObserverSource {
public:
  explicit ObserverSource(const Registry& registry) {
    if (const auto* ctx = registry.ctx().find<donner::components::TreeMutationContext>()) {
      observer_ = ctx->currentObserver();
    }
  }

  [[nodiscard]] std::string_view text() const UTILS_LIFETIME_BOUND {
    return observer_ != nullptr ? observer_->sourceText() : std::string_view();
  }

private:
  std::shared_ptr<const donner::components::TreeObserver> observer_;
};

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

/**
 * Whether \p prefix means the SVG namespace at \p handle.
 *
 * A document made by code declares no namespace, and its writer declares the one of the root
 * element. There, the prefix of the root element means the namespace of the root element.
 *
 * @param handle Entity at the place of the name.
 * @param prefix Prefix of an element name, empty for the default namespace.
 * @return `std::nullopt` if nothing declares \p prefix and \p handle is not in the document tree.
 */
std::optional<bool> MeansSvgNamespace(EntityHandle handle, const RcString& prefix) {
  const Registry& registry = *handle.registry();
  if (const std::optional<RcString> uri =
          registry.ctx().get<xml::components::XMLNamespaceContext>().getNamespaceUri(
              registry, handle.entity(), prefix)) {
    return *uri == xml::components::kSvgNamespaceUri;
  }
  const Entity root = registry.ctx().get<components::SVGDocumentContext>().rootEntity;
  if (!IsEntityAttachedToDocumentRoot(registry, root, handle.entity())) {
    return std::nullopt;
  }
  return registry.get<donner::components::TreeComponent>(root).tagName().namespacePrefix ==
             prefix &&
         registry.get<components::ElementTypeComponent>(root).inSvgNamespace();
}

/// Whether the XML element at \p handle is in the SVG namespace. An SVG element keeps its
/// namespace, because its prefix can have no declaration in a document made by code or in a removed
/// element.
///
/// @return `std::nullopt` if there is no SVG element yet and its name does not say it.
std::optional<bool> IsInSvgNamespace(EntityHandle handle) {
  if (const auto* type = handle.try_get<components::ElementTypeComponent>()) {
    return type->inSvgNamespace();
  }
  return MeansSvgNamespace(
      handle, handle.get<donner::components::TreeComponent>().tagName().namespacePrefix);
}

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
 * @param isSvgNamespace Whether \p node is in the SVG namespace.
 */
ProjectedElement BuildProjectedElement(EntityHandle handle, const xml::XMLNode& node,
                                       bool isSvgNamespace) {
  const xml::XMLQualifiedName tagName(node.tagName());
  if (auto* current = handle.try_get<components::ElementTypeComponent>();
      current != nullptr && current->parsedType() != ElementType::Unknown) {
    current->setInSvgNamespace(isSvgNamespace);
    return {.type = current->parsedType()};
  }

  if (isSvgNamespace) {
    const bool experimentalElementsEnabled =
        handle.registry()->ctx().get<components::SVGDocumentContext>().experimentalElementsEnabled;
    if (const details::ElementCreator create = details::ElementFactory::FindCreator(
            std::string_view(tagName.name), experimentalElementsEnabled)) {
      // INVARIANT: Remove the components of the unknown element first, or the factory adds them a
      // second time.
      handle.remove<components::ElementTypeComponent, components::TransformComponent,
                    components::RenderingBehaviorComponent>();
      (void)create(handle);
      return {.type = handle.get<components::ElementTypeComponent>().type(),
              .builtTypedElement = true};
    }
  }

  if (!handle.all_of<components::ElementTypeComponent>()) {
    (void)details::ElementFactory::CreateUnknownOn(handle, tagName);
  }
  handle.get<components::ElementTypeComponent>().setInSvgNamespace(isSvgNamespace);
  return {.type = ElementType::Unknown};
}

ProjectedElement EnsureProjectedElementComponents(EntityHandle handle, const xml::XMLNode& node,
                                                  bool isSvgNamespace) {
  const ProjectedElement projected = BuildProjectedElement(handle, node, isSvgNamespace);
  if (projected.type == ElementType::Style) {
    // INVARIANT: Create the stylesheet, as the parser does for a `<style>` that it loads.
    // ProjectStyleContents() only updates an existing one and would skip the rules.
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
    ++renderState.counters.replacedSubtreeVisits;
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
  // INVARIANT: Style the whole tree again. Removing a child can change what `:nth-child`, `:empty`
  // and the sibling combinators match, for elements that have no dirty flag.
  renderState.requestFullStyleRecompute();

  parentHandle.get_or_emplace<components::DirtyFlagsComponent>().mark(
      components::DirtyFlagsComponent::All);
}

void MarkDirtySubtree(EntityHandle handle, uint16_t flags) {
  components::RenderTreeState& renderState = GetRenderTreeState(handle);
  handle.get_or_emplace<components::DirtyFlagsComponent>().mark(flags);

  donner::components::ForAllChildrenRecursive(handle, [&](EntityHandle descendant) {
    ++renderState.counters.replacedSubtreeVisits;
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

void ResetOverLimitTextComponent(EntityHandle handle) {
  auto& text = handle.get<components::TextComponent>();
  if (!text.text.empty() || text.textChunks.size() != 1) {
    text.text = RcString();
    text.textChunks.clear();
    text.textChunks.emplace_back();
    donner::components::ForAllChildren(
        handle, [](EntityHandle child) { child.remove<components::TextChunkPositionComponent>(); });
  }
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  (void)budget.reserve(handle.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::ProjectedText);
  (void)components::InvalidateTextLayout(handle);
}

/// The size of the text or of the style sheet of an element.
struct ProjectedContentSize {
  std::size_t bytes = 0;
  std::size_t chunks = 0;  ///< Texts, and for a text also its child elements.
};

/// Measure the text of \p node, whose entity is \p handle. This reads no children if it is known to
/// have too many parts.
ParseResult<ProjectedContentSize> CountTextProjection(EntityHandle handle,
                                                      const xml::XMLNode& node) {
  ProjectedContentSize size;
  const std::size_t maximumChunks =
      handle.registry()->ctx().get<components::SVGDocumentContext>().maximumContentProjectionChunks;
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  const auto tooManyChunks = [&node] {
    return ParseDiagnostic::Error("Text content has too many chunks",
                                  node.getNodeLocation().value_or(FallbackRange()));
  };
  if (handle.all_of<components::TextPartsOverLimitComponent>()) {
    return tooManyChunks();
  }
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    ++mutations.textSiblingsRead;
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      ++size.chunks;
      if (const auto value = child->value();
          value && !CheckedAddProjectionSize(size.bytes, value->size())) {
        return ParseDiagnostic::Error("Text content size overflow",
                                      node.getNodeLocation().value_or(FallbackRange()));
      }
    } else if (child->type() == xml::XMLNode::Type::Element) {
      ++size.chunks;
    }
    if (size.chunks > maximumChunks) {
      components::CountPartsOverLimit(handle, maximumChunks);
      return tooManyChunks();
    }
  }
  return size;
}

std::optional<ParseDiagnostic> ProjectTextContents(EntityHandle handle, const xml::XMLNode& node) {
  if (!handle.all_of<components::TextComponent>()) {
    return std::nullopt;
  }

  const ParseResult<ProjectedContentSize> size = CountTextProjection(handle, node);
  if (size.hasError()) {
    ResetOverLimitTextComponent(handle);
    return size.error();
  }
  const auto [contentBytes, chunkCount] = size.result();
  const std::optional<std::size_t> projectedBytes = ProjectedContentBytes(contentBytes, chunkCount);
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  if (!projectedBytes.has_value() ||
      !budget.reserve(handle.entity(), *projectedBytes,
                      components::ParsedPayloadResourceBudget::Category::ProjectedText)) {
    if (!projectedBytes.has_value()) {
      budget.recordRejection();
    }
    ResetOverLimitTextComponent(handle);
    return ParseDiagnostic::Error("Text content exceeds the document parsed-payload budget",
                                  node.getNodeLocation().value_or(FallbackRange()));
  }

  auto& text = handle.get<components::TextComponent>();
  components::ProjectDirectText(text, handle, contentBytes);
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
                                 const xml::XMLNode& node, std::string_view combined,
                                 std::span<const xml::XMLSourceDelta> deltas,
                                 css::EditedRuleWindow* changed) {
  if (deltas.size() != 1 || previous.ownRules()) {
    return false;
  }
  const auto& delta = deltas.front();
  // INVARIANT: The text in front of the edit did not change, so the edit is at the same place in
  // the old text. `applyTextEdit` refuses an edit that does not turn the old text into the new one.
  const auto offset = MapContiguousStyleEdit(components::ReadStylesheetPositions(node),
                                             delta.offset, delta.insertedLength);
  const std::string_view oldText(previous.text);
  if (!offset || *offset > oldText.size() ||
      oldText.substr(*offset, delta.removedLength).find('&') != std::string_view::npos ||
      combined.substr(*offset, delta.insertedLength).find('&') != std::string_view::npos) {
    return false;
  }
  return projected.applyTextEdit(previous, combined, *offset, delta.removedLength,
                                 delta.insertedLength, changed);
}

ParseResult<ProjectedContentSize> FallbackDirectStyleSize(const xml::XMLNode& node,
                                                          std::size_t maximumChunks) {
  ProjectedContentSize size{0, 0};
  if (const std::optional<RcString> value = node.value(); value.has_value()) {
    size = ProjectedContentSize{value->size(), value->empty() ? std::size_t{0} : std::size_t{1}};
  }
  if (size.chunks > maximumChunks) {
    return ParseDiagnostic::Error("Stylesheet has too many content chunks",
                                  node.getNodeLocation().value_or(FallbackRange()));
  }
  return size;
}

ParseResult<ProjectedContentSize> CountStyleProjection(const xml::XMLNode& node,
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
             ? ParseResult<ProjectedContentSize>(ProjectedContentSize{contentBytes, chunkCount})
             : FallbackDirectStyleSize(node, maximumChunks);
}

struct ProjectedStyleContents {
  std::string text;
  /// Estimated size of the text and its chunks in memory.
  std::size_t sourceBytes = 0;
};

ParseDiagnostic StylesheetBudgetError(const xml::XMLNode& node) {
  return ParseDiagnostic::Error("Stylesheet exceeds the document parsed-payload budget",
                                node.getNodeLocation().value_or(FallbackRange()));
}

/// Read the child text content of \p node. Text inside other children, such as elements, is not
/// part of it.
ProjectedStyleContents ReadStyleProjection(const xml::XMLNode& node, std::size_t contentBytes) {
  std::string combined;
  combined.reserve(contentBytes);
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      if (const std::optional<RcString> value = child->value()) {
        combined += *value;
      }
    }
  }
  return ProjectedStyleContents{std::move(combined)};
}

std::optional<css::EditedRuleWindow> ParseProjectedStylesheet(
    components::StylesheetComponent& projected, const components::StylesheetComponent& previous,
    const xml::XMLNode& node, std::string_view text, std::span<const xml::XMLSourceDelta> deltas) {
  css::EditedRuleWindow changed{};
  if (ProjectIncrementalStyleEdit(projected, previous, node, text, deltas, &changed)) {
    projected.importGeneration = previous.importGeneration;
    return changed;
  }
  projected.parseStylesheet(text);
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
  // INVARIANT: Do not narrow the edit if its length changed and a rule after it keeps source
  // offsets, or elements that are not styled again keep the old offsets.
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

/// Read the CSS text of \p node, if parsing it fits the limits of the document. After an error, the
/// caller must call \ref ResetOverLimitStyleComponent, which also releases the bytes.
ParseResult<ProjectedStyleContents> ReadStyleWithinLimits(EntityHandle handle,
                                                          const xml::XMLNode& node) {
  auto& context = handle.registry()->ctx();
  auto& budget = context.get<components::ParsedPayloadResourceBudget>();
  constexpr auto kStylesheet = components::ParsedPayloadResourceBudget::Category::Stylesheet;
  const auto counts = CountStyleProjection(
      node, context.get<components::SVGDocumentContext>().maximumContentProjectionChunks);
  if (counts.hasError()) {
    budget.recordRefusal(handle.entity(), kStylesheet);
    return counts.error();
  }
  const auto [contentBytes, chunkCount] = counts.result();
  const std::optional<std::size_t> projectedSourceBytes =
      ProjectedContentBytes(contentBytes, chunkCount);
  if (!projectedSourceBytes.has_value() ||
      !budget.reserve(handle.entity(), *projectedSourceBytes, kStylesheet)) {
    if (!projectedSourceBytes.has_value()) {
      budget.recordRefusal(handle.entity(), kStylesheet);
    }
    return StylesheetBudgetError(node);
  }
  const std::optional<std::size_t> preflightBytes =
      components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(
          contentBytes, *projectedSourceBytes);
  if (!preflightBytes.has_value() ||
      !budget.canReserve(handle.entity(), *preflightBytes, kStylesheet)) {
    budget.recordRefusal(handle.entity(), kStylesheet);
    return StylesheetBudgetError(node);
  }

  ProjectedStyleContents contents = ReadStyleProjection(node, contentBytes);
  contents.sourceBytes = *projectedSourceBytes;
  return contents;
}

/// Reserve the bytes that \p projected, parsed from \p sourceBytes of \p node, keeps in memory.
/// They replace the bytes that \p handle had reserved for its stylesheet. The same holds after an
/// error as for \ref ReadStyleWithinLimits.
std::optional<ParseDiagnostic> ReserveStylesheet(EntityHandle handle, const xml::XMLNode& node,
                                                 std::size_t sourceBytes,
                                                 const components::StylesheetComponent& projected) {
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> retainedBytes = StylesheetPayloadBytes(
      sourceBytes, projected.stylesheet.securityStats(), projected.selectorCacheBytes());
  if (!retainedBytes.has_value()) {
    budget.recordRefusal(handle.entity(),
                         components::ParsedPayloadResourceBudget::Category::Stylesheet);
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
  for (std::optional<xml::XMLNode> child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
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
  // INVARIANT: The text is kept as one string, so it counts as one chunk for any number of nodes.
  const std::optional<std::size_t> bytes =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(rawText.size(), 1);
  // INVARIANT: The old text stays in use if the new one does not fit, so this is no refusal of the
  // contents, which would release its bytes.
  if (!bytes.has_value() ||
      !budget.canReserve(handle.entity(), *bytes,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget.recordRejection();
    return StylesheetBudgetError(node);
  }
  (void)budget.reserve(handle.entity(), *bytes,
                       components::ParsedPayloadResourceBudget::Category::Stylesheet);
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

/// Remove the rules or the text of \p stylesheet, which belongs to \p handle, and release its
/// bytes.
void ResetOverLimitStyleComponent(EntityHandle handle,
                                  components::StylesheetComponent& stylesheet) {
  stylesheet = stylesheet.withoutContents();
  (void)handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>().reserve(
      handle.entity(), 0, components::ParsedPayloadResourceBudget::Category::Stylesheet);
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

  // INVARIANT: Keep rules that were set apart from the text if the text is the same.
  if (stylesheet->ownRules() && std::string_view(contents.result().text) == stylesheet->text) {
    return std::nullopt;
  }

  const std::size_t sourceBytes = contents.result().sourceBytes;
  components::StylesheetComponent projected = stylesheet->withoutContents();
  const auto changed =
      ParseProjectedStylesheet(projected, *stylesheet, node, contents.result().text, deltas);
  // INVARIANT: Keep a disabled stylesheet disabled if its text is the same. An edit elsewhere, such
  // as an `xmlns` edit on an ancestor, also gets here.
  projected.disabled = stylesheet->disabled && projected.text == stylesheet->text;
  if (auto diagnostic = ReserveStylesheet(handle, node, sourceBytes, projected)) {
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return diagnostic;
  }
  // INVARIANT: Do not narrow an edit that enables a disabled stylesheet. That brings back every
  // rule, not only the edited ones.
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
    ResetOverLimitStyleComponent(handle, *stylesheet);
    return contents.error();
  }

  components::StylesheetComponent projected = stylesheet->withoutContents();
  projected.parseStylesheet(std::string_view(contents.result().text));
  projected.disabled = stylesheet->disabled && projected.text == stylesheet->text;
  if (auto diagnostic = ReserveStylesheet(handle, node, contents.result().sourceBytes, projected)) {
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

/// Free the removed nodes that nothing refers to. This never waits: if another thread uses the
/// document now, a later edit frees them.
void FreeRemovedNodes(DocumentState& state) {
  if (const std::optional<DocumentWriteAccess> access = state.tryWrite()) {
    components::NodeLifetimeCollector::CollectPutOff(state.registry());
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

/// Whether the type of \p element has a component with a reference that is read from its `href`. An
/// element that left the SVG namespace still has that component.
bool HasReferenceType(EntityHandle element) {
  constexpr std::array kTypes{ElementType::A,        ElementType::FeImage,
                              ElementType::Filter,   ElementType::Image,
                              ElementType::MPath,    ElementType::LinearGradient,
                              ElementType::Pattern,  ElementType::RadialGradient,
                              ElementType::TextPath, ElementType::Use};
  const auto* type = element.try_get<components::ElementTypeComponent>();
  return type != nullptr && std::ranges::find(kTypes, type->parsedType()) != kTypes.end();
}

/// The `href` that \p handle uses. An element without room for its attributes uses none.
std::optional<RcString> EffectiveHrefAttribute(EntityHandle handle) {
  const auto* attributes = handle.try_get<donner::components::AttributesComponent>();
  if (attributes == nullptr || handle.all_of<components::NoAttributeRoomComponent>()) {
    return std::nullopt;
  }
  if (auto plain = attributes->getAttribute(xml::XMLQualifiedNameRef("href"))) {
    return plain;
  }
  return xml::components::FindXLinkAttribute(*handle.registry(), handle.entity(), *attributes,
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
                    components::LoadedSVGImageComponent, components::LoadedLottieImageComponent>();
      components::LayoutSystem().invalidate(handle);
    }
    return;
  }
  if (!existing && nextHref.empty()) {
    return;
  }
  if (!existing || prevHref != nextHref) {
    handle.get_or_emplace<components::ImageComponent>().href = nextHref;
    handle.remove<components::LoadedImageComponent, components::LoadedSVGImageComponent,
                  components::LoadedLottieImageComponent>();
    components::LayoutSystem().invalidate(handle);
  }
}

/// Set the reference in the component of \p handle, if it has one.
/// @return Whether the reference changed.
template <typename Component>
bool UpdateReference(EntityHandle handle, const std::optional<Reference>& reference) {
  auto* component = handle.try_get<Component>();
  return component != nullptr && std::exchange(component->href, reference) != reference;
}

void ReconcilePaintHref(EntityHandle handle, ElementType type,
                        const std::optional<RcString>& nonEmptyHref) {
  const std::optional<Reference> reference =
      nonEmptyHref ? std::optional<Reference>(Reference(*nonEmptyHref)) : std::nullopt;
  const bool changed = type == ElementType::Pattern
                           ? UpdateReference<components::PatternComponent>(handle, reference)
                           : UpdateReference<components::GradientComponent>(handle, reference);
  if (changed) {
    components::ShadowTreeSystem().teardownInstances(handle);
    handle.remove<components::ComputedShadowTreeComponent>();
  }
}

void ReconcileFilterHref(EntityHandle handle, ElementType type,
                         const std::optional<RcString>& href) {
  if (details::ReconcileFilterElementHref(handle, href) && type == ElementType::FeImage) {
    ReconcileImageComponentHref(handle, href, /*removeWhenEmpty=*/true);
  }
}

void ReconcileUseHref(EntityHandle handle, const std::optional<RcString>& nonEmptyHref) {
  const auto* shadowTree = handle.try_get<components::ShadowTreeComponent>();
  if ((shadowTree != nullptr ? shadowTree->mainHref() : std::nullopt) != nonEmptyHref) {
    RetargetUseFromAttributes(handle);
  }
}

void ReconcileLinkOrTextHref(EntityHandle handle, ElementType type,
                             const std::optional<RcString>& href,
                             const std::optional<RcString>& nonEmptyHref) {
  if (type == ElementType::A) {
    // INVARIANT: An `<a>` has this component only once it had a valid `href`.
    if (href || handle.all_of<components::HyperlinkComponent>()) {
      handle.get_or_emplace<components::HyperlinkComponent>().href = href.value_or(RcString());
    }
    return;
  }
  if (type == ElementType::TextPath) {
    auto* textPath = handle.try_get<components::TextPathComponent>();
    const RcString nextHref = href.value_or(RcString());
    if (textPath != nullptr && textPath->href != nextHref) {
      textPath->href = nextHref;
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

/// Update the reference that \p handle uses, after the namespaces of its prefixes could change. If
/// it is still the same, this invalidates nothing that depends on it.
void ReconcileElementNamespaceHref(EntityHandle handle) {
  // INVARIANT: Do not ask for an `href` with a prefix. If it was removed while the prefix had
  // another meaning, the element still uses it.
  if (!HasReferenceType(handle)) {
    return;
  }
  // INVARIANT: Compare with the reference of the element itself, not with that of an animation.
  components::RestoreAnimationPresentationForMutation(*handle.registry(), handle.entity());
  const std::optional<RcString> href = EffectiveHrefAttribute(handle);
  const std::optional<RcString> nonEmptyHref = (href && !href->empty()) ? href : std::nullopt;
  const ElementType elementType = handle.get<components::ElementTypeComponent>().parsedType();
  if (elementType == ElementType::Image) {
    ReconcileImageComponentHref(handle, href, /*removeWhenEmpty=*/false);
    return;
  }
  if (IsFilterElementFamily(elementType)) {
    ReconcileFilterHref(handle, elementType, href);
    return;
  }
  if (elementType == ElementType::Use) {
    ReconcileUseHref(handle, nonEmptyHref);
    return;
  }
  ReconcilePaintHref(handle, elementType, nonEmptyHref);
  ReconcileLinkOrTextHref(handle, elementType, href, nonEmptyHref);
}

/// The node behind \p node in document order, or `std::nullopt` behind the last one in \p root.
///
/// @param withChildren Whether the children of \p node come next, if it has any.
std::optional<xml::XMLNode> NextNodeInSubtree(const xml::XMLNode& root, const xml::XMLNode& node,
                                              bool withChildren) {
  if (std::optional<xml::XMLNode> child = node.firstChild(); withChildren && child.has_value()) {
    return child;
  }
  std::optional<xml::XMLNode> current = node;
  while (current.has_value() && *current != root) {
    if (std::optional<xml::XMLNode> sibling = current->nextSibling()) {
      return sibling;
    }
    current = current->parentElement();
  }
  return std::nullopt;
}

/// Call \p visit for each XML element in \p root in document order. If it returns false, the
/// content of that element is left out.
template <typename Visit>
void ForEachXMLElement(const xml::XMLNode& root, const Visit& visit) {
  // INVARIANT: Use no call stack per level. Trees made by code can be deeper than it.
  std::optional<xml::XMLNode> node = root;
  while (node.has_value()) {
    const bool withChildren = node->type() == xml::XMLNode::Type::Element && visit(*node);
    node = NextNodeInSubtree(root, *node, withChildren);
  }
}

void ReconcileSubtreeNamespaceHrefs(EntityHandle root) {
  // INVARIANT: Collect the elements first. A changed reference destroys nodes that are only for
  // drawing.
  std::vector<EntityHandle> elements;
  donner::components::ForAllChildrenRecursive(root, [&elements](EntityHandle node) {
    if (HasReferenceType(node)) {
      elements.push_back(node);
    }
  });
  for (const EntityHandle element : elements) {
    ReconcileElementNamespaceHref(element);
  }
}

/// Whether \p prefix means the SVG namespace at \p element, where its declaration was just set or
/// removed, or `std::nullopt` if the elements with that prefix keep their namespace.
std::optional<bool> MeansSvgNamespaceAfterChange(EntityHandle element, const RcString& prefix) {
  const Registry& registry = *element.registry();
  const Entity root = registry.ctx().get<components::SVGDocumentContext>().rootEntity;
  const bool isDeclared = registry.ctx()
                              .get<xml::components::XMLNamespaceContext>()
                              .getNamespaceUri(registry, element.entity(), prefix)
                              .has_value();
  // INVARIANT: The root element without its declaration is in no namespace. Nothing else in the
  // document says which one its prefix means.
  return element.entity() == root && !isDeclared ? std::make_optional(false)
                                                 : MeansSvgNamespace(element, prefix);
}

/// Whether \p element has its own declaration of \p prefix.
bool DeclaresPrefix(EntityHandle element, const RcString& prefix) {
  const auto* attributes = element.try_get<donner::components::AttributesComponent>();
  return attributes != nullptr && attributes->hasNamespaceOverrides() &&
         std::ranges::any_of(attributes->attributes(), [&](const xml::XMLQualifiedNameRef& name) {
           return xml::DeclaredNamespacePrefix(name) == prefix;
         });
}

/// Update which elements at and below \p element are in the SVG namespace, after its declaration
/// of \p prefix was set or removed. An element with another prefix keeps its namespace, and so
/// does everything below another declaration of the same prefix.
void UpdateNamespaceMembership(EntityHandle element, const RcString& prefix) {
  const std::optional<bool> isSvgNamespace = MeansSvgNamespaceAfterChange(element, prefix);
  if (!isSvgNamespace.has_value()) {
    return;
  }
  donner::components::ForAllChildrenRecursivePruned(element, [&](EntityHandle node) {
    if (node.all_of<components::ShadowEntityComponent>() ||
        (node != element && DeclaresPrefix(node, prefix))) {
      return false;
    }
    if (auto* type = node.try_get<components::ElementTypeComponent>();
        type != nullptr &&
        node.get<donner::components::TreeComponent>().tagName().namespacePrefix == prefix) {
      type->setInSvgNamespace(*isSvgNamespace);
    }
    return true;
  });
}

using ReconcileNamespaceFn = void (*)(SVGDocumentHandle, EntityHandle,
                                      const xml::XMLQualifiedNameRef&);

void RecordModelHookDiagnostic(Registry& registry, ParseDiagnostic diagnostic) {
  if (auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
      docCtx != nullptr && !docCtx->lastModelHookDiagnostic.has_value()) {
    docCtx->lastModelHookDiagnostic = std::move(diagnostic);
  }
}

/// Set the values of the attributes of \p element, or remove the values and keep the attributes.
void UpdateAttributeValues(SVGElement element, bool hasValues) {
  const EntityHandle handle = element.unsafeEntityHandle();
  std::vector<std::pair<xml::XMLQualifiedName, RcString>> attributes;
  if (const auto* current = handle.try_get<donner::components::AttributesComponent>()) {
    for (const xml::XMLQualifiedNameRef& name : current->attributes()) {
      attributes.emplace_back(name, current->getAttribute(name).value());
    }
  }
  for (const auto& [name, value] : attributes) {
    bool isApplied = false;
    if (hasValues) {
      (void)ApplyLoadedCommonAttribute(element, name, value, &isApplied);
    } else {
      RemoveLoadedCommonAttribute(element, name);
    }
    if (!isApplied) {
      (void)ApplyEditedTypedAttribute(element, name);
    }
  }
  if (hasValues || attributes.empty()) {
    return;
  }
  auto& kept = handle.get_or_emplace<donner::components::AttributesComponent>();
  for (const auto& [name, value] : attributes) {
    kept.setAttribute(*handle.registry(), name, value);
  }
}

/// Remove the text or the style rules that \p element uses, and keep its child nodes and the bytes
/// of its attributes.
void RemoveContentsInUse(EntityHandle element) {
  if (element.all_of<components::TextComponent>()) {
    ResetOverLimitTextComponent(element);
  }
  if (auto* stylesheet = element.try_get<components::StylesheetComponent>()) {
    ResetOverLimitStyleComponent(element, *stylesheet);
  }
  if (auto* descriptive = element.try_get<components::DescriptiveTextComponent>()) {
    descriptive->text = RcString();
    (void)element.registry()->ctx().get<components::ParsedPayloadResourceBudget>().reserve(
        element.entity(), 0, components::ParsedPayloadResourceBudget::Category::ProjectedText);
  }
  components::TreeMutation::InvalidateTextContentStyles(element);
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

/// Tell the selectors whether the text of \p element is in use, after it was read.
void FinishContents(EntityHandle element, bool hasContents, bool contentsReparsed) {
  if (hasContents) {
    components::CompleteSelectorContentProjection(element, contentsReparsed);
  } else if (contentsReparsed) {
    components::RejectSelectorContentProjection(element);
  }
}

void KeepFirstDiagnostic(std::optional<ParseDiagnostic>& first,
                         std::optional<ParseDiagnostic> diagnostic) {
  if (!first.has_value()) {
    first = std::move(diagnostic);
  }
}

/// Reserve the bytes of the style that the new value of \p name gives to \p handle, if the style
/// gets smaller. Both the style and the text count toward one budget, and a longer text can fit
/// only after the bytes of the old style are free.
void ReserveSmallerStylePayload(EntityHandle handle, const xml::XMLQualifiedNameRef& name) {
  constexpr auto kStylePayload = components::ParsedPayloadResourceBudget::Category::StylePayload;
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::size_t reserved = budget.reservedBytes(handle.entity(), kStylePayload);
  const auto* attributes = handle.try_get<donner::components::AttributesComponent>();
  if (reserved == 0 || attributes == nullptr) {
    return;
  }
  const std::optional<RcString> value = attributes->getAttribute(name);
  const std::optional<std::size_t> attributeBytes = components::AttributePayloadBytes(handle);
  if (!value.has_value() || !attributeBytes.has_value()) {
    return;
  }
  const std::optional<std::size_t> styleBytes = ProspectiveStylePayloadBytes(handle, name, *value);
  if (styleBytes.has_value() && *styleBytes < reserved &&
      FitsCombinedAttributeAndStylePayload(budget, handle.entity(), attributeBytes, *styleBytes)) {
    (void)budget.reserve(handle.entity(), *styleBytes, kStylePayload);
  }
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
  ReserveSmallerStylePayload(handle, name);
  const bool fits = components::ReserveAttributes(handle);
  if (!fits) {
    RecordModelHookDiagnostic(
        *handle.registry(),
        ParseDiagnostic::Error("Attribute payload exceeds the document parsed-payload budget",
                               FallbackRange()));
  }
  // INVARIANT: A declaration has its meaning for the names of all elements inside, also if the
  // attributes of this element do not fit.
  if (xml::DeclaredNamespacePrefix(name).has_value()) {
    if (SVGDocumentHandle state = weakState.lock()) {
      reconcileNamespace(std::move(state), handle, name);
    }
    return;
  }
  if (!fits) {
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

/// See \ref components::SVGDocumentContext::readNewCssContents.
std::optional<ParseDiagnostic> ReadNewCssContents(EntityHandle element) {
  const std::optional<xml::XMLNode> node = ResolveContentTargetNode(element);
  if (!node.has_value()) {
    return std::nullopt;
  }
  std::optional<ParseDiagnostic> diagnostic = ParseNewStyleContents(element, *node);
  MarkStylesheetChanged(element);
  return diagnostic;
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
  const RcString text(components::ReadTextContent(ancestor));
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
    if (type != nullptr && IsDescriptiveElementType(type->type()) &&
        !ancestor.all_of<components::NoAttributeRoomComponent>()) {
      UpdateDescriptiveAncestorWithinBudget(ancestor);
    }
  }
}

/// Read the text or the style rules of \p element, whose node is \p node.
void ReadContentsInUse(EntityHandle element, const xml::XMLNode& node, ElementType type) {
  Registry& registry = *element.registry();
  if (type == ElementType::Style) {
    (void)components::GetOrCreateStylesheet(element);
    if (auto diag = ParseNewStyleContents(element, node)) {
      RecordModelHookDiagnostic(registry, std::move(*diag));
    } else {
      MarkStylesheetChanged(element);
    }
  } else if (element.all_of<components::TextComponent>()) {
    if (auto diag = ProjectTextContents(element, node)) {
      RecordModelHookDiagnostic(registry, std::move(*diag));
    }
    (void)components::InvalidateTextLayout(element);
  }
  UpdateDescriptiveAncestors(element);
}

void ApplySvgModelContents(EntityHandle handle) {
  const std::optional<xml::XMLNode> targetNode = ResolveContentTargetNode(handle);
  if (!targetNode.has_value()) {
    return;
  }
  const EntityHandle target = targetNode->entityHandle();
  const auto* docCtx = handle.registry()->ctx().find<const components::SVGDocumentContext>();
  if (targetNode->type() == xml::XMLNode::Type::ProcessingInstruction && docCtx != nullptr) {
    SyncPrologXmlStylesheet(*targetNode, EntityHandle(*handle.registry(), docCtx->rootEntity));
    return;
  }
  if (targetNode->type() != xml::XMLNode::Type::Element) {
    return;
  }
  const auto* type = target.try_get<components::ElementTypeComponent>();
  const bool suppressed = docCtx != nullptr && docCtx->suppressProjectedContentRefreshDepth > 0;
  if (type != nullptr && !suppressed && !target.all_of<components::NoAttributeRoomComponent>()) {
    ReadContentsInUse(target, *targetNode, type->type());
  }
  // INVARIANT: The hooks of a group of changes leave this out, see \ref DeferredContents. So an
  // element without attribute room needs it too.
  components::TreeMutation::InvalidateTextContentStyles(target);
}

/// Like \ref ApplySvgModelContents, after a child element of \p handle was added or removed and its
/// text is still right.
void ApplyChangedChildElement(EntityHandle handle) {
  (void)components::InvalidateTextLayout(handle);
  UpdateDescriptiveAncestors(handle);
  components::TreeMutation::InvalidateTextContentStyles(handle);
}

/// See \ref donner::components::TreeModelHooks::deferContents.
class DeferredContents {
public:
  /// Begin on \p registry.
  explicit DeferredContents(Registry& registry)
      : suppressRefresh_(registry), skipStyles_(registry) {}

private:
  components::ScopedSuppressProjectedContentRefresh suppressRefresh_;
  components::ScopedSkipTextContentStyles skipStyles_;
};

void InstallTreeModelHooks(donner::components::TreeMutationContext& treeMutations,
                           const std::weak_ptr<DocumentState>& weakState,
                           SetAttributeFromMutationFn setAttributeFromMutation,
                           AttributeFromMutationFn removeAttributeFromMutation,
                           AttributeFromMutationFn applyTypedAttribute,
                           ReconcileNamespaceFn reconcileNamespace) {
  auto& hooks = treeMutations.modelHooks;
  // INVARIANT: This hook never changes after the document was created. A tree change calls it to
  // get write access, so another thread can read it at any time.
  if (!hooks.acquireWriteBatch) {
    hooks.acquireWriteBatch = [weakState]() -> std::shared_ptr<void> {
      SVGDocumentHandle state = weakState.lock();
      return state ? std::make_shared<SvgWriteBatch>(std::move(state)) : nullptr;
    };
  }
  hooks.deferContents = [weakState]() -> std::shared_ptr<void> {
    const SVGDocumentHandle state = weakState.lock();
    return state ? std::make_shared<DeferredContents>(state->registry()) : nullptr;
  };
  hooks.isOnlyForDrawing = [](const Registry& registry, Entity entity) {
    return registry.all_of<components::ShadowEntityComponent>(entity);
  };
  hooks.onInsert = [](EntityHandle parent, EntityHandle child, EntityHandle reference) {
    components::TreeMutation::InsertBefore(parent, child, reference);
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
  hooks.applyContents = [](EntityHandle handle) {
    auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
    if (std::exchange(mutations.parentWithCurrentText, entt::null) == handle.entity()) {
      ApplyChangedChildElement(handle);
    } else {
      ApplySvgModelContents(handle);
    }
  };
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
  // INVARIANT: Capture a weak pointer. The registry owns this callback, so a strong one would keep
  // the document alive forever.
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
  ctx.documentUrl = RcString(ResolveDocumentUrl("", settings.documentUrl));
  ctx.invalidateTextLayout = [](EntityHandle handle) {
    (void)components::InvalidateTextLayout(handle);
  };
  ctx.readNewCssContents = &ReadNewCssContents;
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
  registry.ctx().get<donner::components::TreeMutationContext>().modelHooks.documentElement =
      ctx.rootEntity;

  components::ResourceManagerContext& resourceCtx =
      registry.ctx().emplace<components::ResourceManagerContext>(registry);
  resourceCtx.setResourceLoader(std::move(settings.resourceLoader));
  resourceCtx.setProcessingMode(settings.processingMode);
  if (settings.svgParseCallback) {
    resourceCtx.setSvgParseCallback(std::move(settings.svgParseCallback));
  }

  registry.ctx().emplace<xml::components::XMLNamespaceContext>(registry);
  ensureTreeModelHooks(registry);
  if (!ontoEntityHandle) {
    documentState_->setFinishChange(&SVGDocument::divideParsedPayloadBudget);
  }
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
  // INVARIANT: Keep the access until the element holds the node, because its constructor reads the
  // registry and another thread can change it.
  DocumentReadAccess access = documentState_->read();
  return SVGSVGElement(rootEntityHandle());
}

SVGElement SVGDocument::activeElement() const {
  const DocumentReadAccess access = readAccess();
  return DocumentFocus(*this).element().value_or(svgElement());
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
    // INVARIANT: Do not invalidate the render tree or commit a revision for the size that is
    // already set, or a caller that sets it for each frame draws everything again. Such a caller
    // cannot compare it with canvasSize(), which returns the scaled document size.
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
  setAnimationTime(seconds);
  // INVARIANT: A function of a script can release the last handle to the document.
  const SVGDocumentHandle documentState = documentState_;
  if (DocumentScriptHost* const scriptHost = documentState->scriptHost()) {
    scriptHost->setTime(seconds);
  }
}

std::optional<double> SVGDocument::nextScriptTime() {
  DocumentScriptHost* const scriptHost = documentState_->scriptHost();
  return scriptHost != nullptr ? scriptHost->nextTime() : std::nullopt;
}

std::vector<ParseDiagnostic> SVGDocument::takeScriptDiagnostics() {
  DocumentScriptHost* const scriptHost = documentState_->scriptHost();
  return scriptHost != nullptr ? scriptHost->takeDiagnostics() : std::vector<ParseDiagnostic>();
}

void SVGDocument::setAnimationTime(double seconds) {
  DocumentMutationBatch mutation(*documentState_, true);
  DocumentWriteAccess& access = mutation.access();
  Registry& registry = access.registry();
  if (registry.ctx().get<components::SVGDocumentContext>().documentTime == seconds) {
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

ListenerHandle SVGDocument::addEventListener(std::string_view type, EventCallback callback,
                                             const EventListenerOptions& options) {
  if (!callback) {
    return ListenerHandle();
  }
  const DocumentWriteAccess access = documentState_->write();
  return components::AddEventListener(access.registry(), entt::null, type, std::move(callback),
                                      options);
}

bool SVGDocument::removeEventListener(ListenerHandle listener) {
  std::shared_ptr<const components::EventListener> removed;
  {
    const DocumentWriteAccess access = documentState_->write();
    removed = components::TakeEventListener(access.registry(), entt::null, listener);
  }
  return removed != nullptr;
}

Expected<bool, DomError> SVGDocument::dispatchEvent(DomEvent& event) const {
  return event.dispatch(documentState_, std::nullopt);
}

bool SVGDocument::dispatchMouseEvent(EventType type, const SVGElement& target,
                                     std::span<const SVGElement> instancePath) {
  return dispatchAnimationEvent(EventTypeName(type), target, eventBubbles(type), instancePath);
}

bool SVGDocument::dispatchAnimationEvent(std::string_view name, const SVGElement& target,
                                         bool bubbles, std::span<const SVGElement> instancePath) {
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

void SVGDocument::dispatchAnimationEventToPath(std::string_view name,
                                               std::span<const SVGElement> path) {
  if (const DocumentReadAccess access = documentState_->read();
      !components::AnimationSystem().mayWaitForEvent(access.registry(), name)) {
    return;
  }
  DocumentMutationBatch mutation(*documentState_, true);
  Registry& registry = mutation.access().registry();
  std::vector<Entity> entities;
  for (const SVGElement& element : path) {
    if (element.handle_.unsafeRegistry() == &registry) {
      entities.push_back(element.unsafeEntityHandle().entity());
    }
  }
  if (entities.size() != path.size() ||
      registry.ctx().get<components::ResourceManagerContext>().processingMode() !=
          ProcessingMode::DynamicInteractive ||
      !components::AnimationSystem().dispatchEventToPath(
          registry, entities, name,
          registry.ctx().get<components::SVGDocumentContext>().documentTime)) {
    mutation.cancel();
    return;
  }
  components::RenderingContext(registry).invalidateRenderTree();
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
  // INVARIANT: Drop an end at the same time that ended no interval. It came before this begin, and
  // must not end the new interval.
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
  if (documentContext.currentViewId == id && !documentContext.currentViewSpec.has_value()) {
    mutation.cancel();
    return;
  }
  documentContext.currentViewSpec.reset();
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
  // INVARIANT: Invalidate even if no stylesheet here depends on the settings. The images and
  // external documents that this one draws can.
  components::RenderingContext renderingContext(registry);
  renderingContext.setMedia(usedSettings, documentContext.mediaViewport);
  renderingContext.invalidateRenderTree();
}

RcString SVGDocument::documentUrl() const {
  DocumentReadAccess access = documentState_->read();
  return access.registry().ctx().get<components::SVGDocumentContext>().documentUrl;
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
    // INVARIANT: Do not skip this for a fixed canvas, which still fits the intrinsic aspect ratio
    // of the document.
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

std::size_t SVGDocument::nodeCount() const {
  return withReadAccess([](DocumentReadAccess& access) {
    // INVARIANT: Other nodes than elements have a value, and elements can have one too. The
    // entities that Donner creates for the instances of <use> have neither component.
    const Registry& registry = access.registry();
    std::size_t count = registry.view<const components::ElementTypeComponent>().size();
    for (const Entity entity : registry.view<const xml::components::XMLValueComponent>()) {
      count += registry.all_of<components::ElementTypeComponent>(entity) ? 0 : 1;
    }
    return count;
  });
}

SVGDocument::ContentSize SVGDocument::contentSize() const {
  return withReadAccess([](DocumentReadAccess& access) {
    const Registry& registry = access.registry();
    ContentSize result;
    const auto addName = [&result](const xml::XMLQualifiedNameRef& name) {
      result.bytes += name.namespacePrefix.size() + name.name.size();
    };
    for (const Entity entity : registry.view<const components::ElementTypeComponent>()) {
      if (const auto* tree = registry.try_get<donner::components::TreeComponent>(entity)) {
        addName(tree->tagName());
      }
      if (const auto* attributes =
              registry.try_get<donner::components::AttributesComponent>(entity)) {
        result.attributes += attributes->attributeCount();
        attributes->forEachAttributeName([&](const xml::XMLQualifiedNameRef& name) {
          addName(name);
          result.bytes += attributes->getAttribute(name).value_or(RcString()).size();
        });
      }
    }
    // INVARIANT: The value of an element is a copy of its texts.
    for (const auto& [entity, value] :
         registry.view<const xml::components::XMLValueComponent>().each()) {
      result.bytes +=
          registry.all_of<components::ElementTypeComponent>(entity) ? 0 : value.value.size();
    }
    return result;
  });
}

std::size_t SVGDocument::maximumTreeDepth() const {
  return withReadAccess([](DocumentReadAccess& access) {
    using xml::components::XMLDocumentContext;
    const auto* context = access.registry().ctx().find<XMLDocumentContext>();
    const int depth = context != nullptr ? context->maximumSourceEditTreeDepth
                                         : XMLDocumentContext::kDefaultMaximumSourceEditTreeDepth;
    return static_cast<std::size_t>(std::max(depth, 0));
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
  // INVARIANT: Compare the fonts that this target used, not `revision`. One child document can
  // serve several targets, and its revision also changes for the others.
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

/// Refresh the fonts of the child documents, and mark each element that draws one that changed. The
/// source cache keeps the child documents, so they can have font work that is still pending.
/// @return The marked elements.
std::vector<Entity> RefreshChildFontResources(Registry& registry, FontRefreshTraversal& traversal) {
  std::vector<Entity> changedOwners;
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

/// Whether \p element is \p ancestor or inside it.
bool IsSameOrInside(const SVGElement& element, const SVGElement& ancestor) {
  const EntityHandle handle = element.unsafeEntityHandle();
  return donner::components::StepsUpToAncestor(*handle.registry(), handle.entity(),
                                               ancestor.unsafeEntityHandle().entity())
      .has_value();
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

/// Change an attribute in a document with an observer. A value that cannot be used is accepted and
/// reported at the place of the attribute in the source.
xml::ApplySourceEditResult ExecuteAttributeChange(Registry& registry,
                                                  donner::components::TreeChange change) {
  auto& context = registry.ctx().get<components::SVGDocumentContext>();
  context.lastModelHookDiagnostic.reset();
  const EntityHandle element = change.node;
  const xml::XMLQualifiedName name = change.attributeName;

  xml::ApplySourceEditResult result;
  std::vector<donner::components::TreeChange> group{std::move(change)};
  if (const Expected<void, DomError> ok = donner::components::ExecuteTreeChanges(registry, group);
      !ok.has_value()) {
    result.applied = false;
    result.diagnostic = ParseDiagnostic::Error(ok.error().message, FallbackRange());
    return result;
  }
  result.applied = true;
  result.diagnostic = std::exchange(context.lastModelHookDiagnostic, std::nullopt);
  if (const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(element);
      node.has_value() && result.diagnostic.has_value()) {
    result.diagnostic->range = AttributeRange(ObserverSource(registry).text(), *node, name);
  }
  return result;
}

}  // namespace

xml::ApplySourceEditResult SVGDocument::setElementAttribute(const SVGElement& element,
                                                            const xml::XMLQualifiedNameRef& name,
                                                            std::string_view value) {
  return setElementAttributeImpl(element, name, value, /*markSettledTransformPaint=*/true);
}

xml::ApplySourceEditResult SVGDocument::setElementAttributeImpl(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name, std::string_view value,
    bool markSettledTransformPaint) {
  DocumentMutationBatch mutation(*documentState_, /*commitOnScopeExit=*/false);
  const bool isAttached = components::IsEntityAttachedToDocument(
      documentState_->registry(), element.handle_.resolve().entity());
  if (std::optional<ParseDiagnostic> refusal =
          isAttached ? CheckAttributePayloadBudget(element, name, value)
                     : CheckStylePayloadBudget(element, name, value)) {
    return RefusedAttributeEdit(*std::move(refusal));
  }

  if (HasTreeObserver(documentState_->registry())) {
    return ExecuteAttributeChange(
        documentState_->registry(),
        donner::components::TreeChange::SetAttribute(element.handle_.resolve(), name,
                                                     RcString(value), markSettledTransformPaint));
  }

  xml::ApplySourceEditResult result;
  SVGElement mutableElement(element.handle_);
  result.diagnostic = setAttributeLikeParse(
      mutableElement, name, value, /*reportTypedDiagnostic=*/true, markSettledTransformPaint);
  (void)components::ReserveAttributes(element.handle_.resolve());
  if (xml::DeclaredNamespacePrefix(name).has_value()) {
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
  if (HasTreeObserver(documentState_->registry())) {
    return ExecuteAttributeChange(
        documentState_->registry(),
        donner::components::TreeChange::RemoveAttribute(element.handle_.resolve(), name));
  }

  xml::ApplySourceEditResult result;
  SVGElement mutableElement(element.handle_);
  const bool removesDeclaration =
      xml::DeclaredNamespacePrefix(name).has_value() && mutableElement.hasAttribute(name);
  mutableElement.removeAttributeFromXMLMutation(name);
  result.diagnostic = ApplyEditedTypedAttribute(mutableElement, name);
  (void)components::ReserveAttributes(element.handle_.resolve());
  if (removesDeclaration) {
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
  const DocumentMutationBatch mutation(*documentState_);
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
  auto& context = documentState_->registry().ctx().get<components::SVGDocumentContext>();
  context.lastModelHookDiagnostic.reset();
  {
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    (void)EnsureXMLSubtreeForSVGElement(document, element);
    const Expected<void, DomError> inserted = internal::InsertWithSvgNames(
        {.parent = parent.handle_.resolve(), .root = element.handle_.resolve()},
        [&]() -> Expected<void, DomError> {
          if (HasTreeObserver(documentState_->registry())) {
            std::vector<donner::components::TreeChange> group{
                donner::components::TreeChange::InsertNode(
                    parent.handle_.resolve(), element.handle_.resolve(),
                    referenceElement ? referenceElement->handle_.resolve() : EntityHandle())};
            return donner::components::ExecuteTreeChanges(documentState_->registry(), group);
          }
          components::TreeMutation::InsertBefore(
              parent.handle_, element.handle_,
              referenceElement ? referenceElement->handle_ : EntityHandle());
          return {};
        });
    if (!inserted) {
      result.applied = false;
      result.diagnostic = ParseDiagnostic::Error(inserted.error().message, FallbackRange());
      return result;
    }
    if (const std::optional<xml::XMLNode> insertedNode =
            xml::XMLNode::TryCast(element.unsafeEntityHandle())) {
      result.diagnostic =
          reprojectXMLSubtreeNonIncremental(*insertedNode, /*contentsReparsed=*/true);
      buildInsertedXMLElements(insertedNode->entityHandle());
      KeepFirstDiagnostic(result.diagnostic,
                          std::exchange(context.lastModelHookDiagnostic, std::nullopt));
    }
    result.applied = true;
  }
  components::NodeLifetimeCollector::CollectPutOff(documentState_->registry());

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
  DocumentMutationBatch mutation(*documentState_);
  DocumentWriteAccess& access = mutation.access();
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
      .parseEditedElementContents(ObserverSource(documentState_->registry()).text(),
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
  const ObserverSource source(*handle.registry());
  const std::string_view src = source.text();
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
  const DocumentMutationBatch mutation(*documentState_);
  change();
  if (insertedNode.valid()) {
    buildInsertedXMLElements(insertedNode);
  }
}

void SVGDocument::buildInsertedXMLElements(EntityHandle handle) {
  if (!handle.valid()) {
    return;
  }
  const int insertedDepth = donner::components::StepsUpToAncestor(
                                *handle.registry(), handle.entity(), rootEntityHandle().entity())
                                .value_or(0);
  if (insertedDepth == 0) {
    return;
  }
  ReconcileSubtreeNamespaceHrefs(handle);
  const auto* xmlContext = registry().ctx().find<xml::components::XMLDocumentContext>();
  if (xmlContext == nullptr) {
    return;
  }

  const std::vector<xml::XMLNode> untypedElements =
      CollectUntypedElements(handle, insertedDepth + 1, xmlContext->maximumSourceEditTreeDepth);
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
  const RcString prefix(node.tagName().namespacePrefix);
  const ProjectedElement projected = EnsureProjectedElementComponents(
      handle, node, MeansSvgNamespace(handle, prefix).value_or(false));
  const bool attributesFit = components::ReserveAttributes(handle);
  if (attributesFit) {
    SVGElement element(handle);
    // INVARIANT: Do not leave the attributes to parseBuiltElement alone. It stops at the first
    // error, and the attributes after that would be missing.
    for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
      if (const std::optional<RcString> value = node.getAttribute(name)) {
        (void)ApplyLoadedCommonAttribute(element, name, *value, nullptr);
      }
    }
    const auto& parseBuiltElement =
        handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
    if (projected.builtTypedElement && parseBuiltElement) {
      (void)parseBuiltElement(ObserverSource(*handle.registry()).text(), element, node);
    }
  }
  const bool hasContents =
      attributesFit && !ProjectTextContents(handle, node) && !ParseNewStyleContents(handle, node);
  FinishContents(handle, hasContents, /*contentsReparsed=*/true);
}

namespace internal {

std::optional<ParseDiagnostic> ProjectXMLSubtree(SVGDocument& document, const xml::XMLNode& node,
                                                 bool contentsReparsed,
                                                 std::span<const xml::XMLSourceDelta> deltas,
                                                 bool withDescendants) {
  const DocumentMutationBatch mutation(*document.documentState_);
  return document.projectXMLSubtree(node, contentsReparsed, deltas, withDescendants);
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

namespace {

/// The category of the contents of \p element, or `std::nullopt` if they get no bytes. That is a
/// `<style>` with another type than CSS, see \ref ReleaseTextOfOtherStyleType.
std::optional<components::ParsedPayloadResourceBudget::Category> DividedContentsCategory(
    EntityHandle element) {
  using Category = components::ParsedPayloadResourceBudget::Category;
  if (element.get<components::ElementTypeComponent>().type() != ElementType::Style) {
    return Category::ProjectedText;
  }
  const auto* stylesheet = element.try_get<components::StylesheetComponent>();
  return stylesheet == nullptr || stylesheet->isCssType() ? std::optional(Category::Stylesheet)
                                                          : std::nullopt;
}

/// Whether an element in the document has no room for its attributes or its contents, and could
/// have room now.
bool NeedsBudgetDivision(Registry& registry) {
  const auto* budget = registry.ctx().find<components::ParsedPayloadResourceBudget>();
  if (budget == nullptr || !budget->hasChanged()) {
    return false;
  }
  // INVARIANT: Leave out contents that free bytes cannot help, or one style sheet with too many
  // parts makes each change as slow as the whole document. A `<style>` whose type is no longer CSS
  // only gives up its mark.
  const auto canBeDivided = [&registry, budget](Entity entity) {
    return components::IsEntityAttachedToDocument(registry, entity) &&
           (!budget->areContentsOverOtherLimit(entity) ||
            !DividedContentsCategory(EntityHandle(registry, entity)).has_value());
  };
  return components::HasElementWithoutAttributes(registry) ||
         std::ranges::any_of(budget->refusedContents(), canBeDivided);
}

/// Release the bytes and the copy of the text of \p element, a `<style>` with another type than
/// CSS. The text has no effect, and a parse leaves it only in the nodes and reserves nothing for
/// it.
void ReleaseTextOfOtherStyleType(EntityHandle element) {
  auto& budget = element.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  (void)budget.reserve(element.entity(), 0,
                       components::ParsedPayloadResourceBudget::Category::Stylesheet);
  budget.forgetRefusedContents(element.entity());
  auto& stylesheet = element.get<components::StylesheetComponent>();
  stylesheet.text = RcString();
  stylesheet.sourceMap = components::StylesheetSourceMap();
  if (element.all_of<components::SelectorRejectedTextTag>()) {
    components::AcceptSelectorTextValueProjection(element);
    components::TreeMutation::InvalidateTextContentStyles(element);
  }
}

/// Release the bytes of the attributes and the contents of \p elements.
/// @return The bytes that the contents of each element had.
std::vector<std::size_t> ReleaseValues(Registry& registry, const std::vector<Entity>& elements) {
  auto& budget = registry.ctx().get<components::ParsedPayloadResourceBudget>();
  std::vector<std::size_t> contentBytes;
  contentBytes.reserve(elements.size());
  for (const Entity entity : elements) {
    auto* noRoom = registry.try_get<components::NoAttributeRoomComponent>(entity);
    if (noRoom != nullptr && budget.hasReservation(entity)) {
      noRoom->isEmptied = false;
    }
    (void)budget.reserve(entity, 0, components::ParsedPayloadResourceBudget::Category::Attribute);
    const auto category = DividedContentsCategory(EntityHandle(registry, entity));
    contentBytes.push_back(category ? budget.reservedBytes(entity, *category) : 0);
    if (category) {
      (void)budget.reserve(entity, 0, *category);
    } else {
      ReleaseTextOfOtherStyleType(EntityHandle(registry, entity));
    }
  }
  return contentBytes;
}

/// The bytes that must be free to read the text or the style sheet of \p element from its nodes, or
/// `std::nullopt` if it is over another limit.
std::optional<std::size_t> BytesToReadContents(EntityHandle element) {
  const ElementType type = element.get<components::ElementTypeComponent>().type();
  const bool hasText = element.all_of<components::TextComponent>();
  if (!hasText && type != ElementType::Style && !IsDescriptiveElementType(type)) {
    return 0;
  }
  const std::optional<xml::XMLNode> node = ResolveContentTargetNode(element);
  if (!node.has_value()) {
    return std::nullopt;
  }
  const auto size = hasText ? CountTextProjection(element, *node)
                            : CountStyleProjection(*node, element.registry()
                                                              ->ctx()
                                                              .get<components::SVGDocumentContext>()
                                                              .maximumContentProjectionChunks);
  if (size.hasError()) {
    return std::nullopt;
  }
  const auto [contentBytes, chunkCount] = size.result();
  const std::optional<std::size_t> bytes = ProjectedContentBytes(contentBytes, chunkCount);
  return type == ElementType::Style && bytes.has_value()
             ? components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(
                   contentBytes, *bytes)
             : bytes;
}

/// Keep the text or the style sheet of \p element in use if there is room for it, and remove it
/// otherwise. If it is not in use because it had no room, use it once there is room.
///
/// @param bytesBefore Bytes that the contents had in the budget.
void DivideContents(EntityHandle element, std::size_t bytesBefore) {
  const auto category = DividedContentsCategory(element);
  if (!category.has_value()) {
    return;
  }
  auto& budget = element.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const Entity entity = element.entity();
  const std::optional<std::size_t> bytesToRead = BytesToReadContents(element);
  if (budget.refusedContents().contains(entity)) {
    if (!bytesToRead.has_value()) {
      budget.noteContentsOverOtherLimit(entity);
    } else if (budget.canReserve(entity, *bytesToRead, *category)) {
      budget.forgetRefusedContents(entity);
      components::AcceptSelectorTextValueProjection(element);
      ApplySvgModelContents(element);
    }
    return;
  }
  if (!budget.canReserve(entity, bytesToRead.value_or(bytesBefore), *category) ||
      !budget.reserve(entity, bytesBefore, *category)) {
    budget.recordRefusal(entity, *category);
    RemoveContentsInUse(element);
  }
}

}  // namespace

void SVGDocument::divideParsedPayloadBudget(Registry& registry) {
  if (!NeedsBudgetDivision(registry)) {
    return;
  }
  SVGDocument document(
      registry.ctx().get<components::SVGDocumentContext>().getSharedDocumentState());
  const std::vector<Entity> elements =
      CollectAttachedElementsPreOrder(registry, document.rootEntityHandle().entity());
  auto& budget = registry.ctx().get<components::ParsedPayloadResourceBudget>();
  const std::vector<std::size_t> contentBytes = ReleaseValues(registry, elements);
  for (std::size_t i = 0; i < elements.size(); ++i) {
    const EntityHandle element(registry, elements[i]);
    const auto* noRoom = element.try_get<components::NoAttributeRoomComponent>();
    const bool hadRoom = noRoom == nullptr;
    const bool isEmptied = noRoom != nullptr && noRoom->isEmptied;
    const bool hasRoom = components::ReserveAttributes(element);
    if (hadRoom && hasRoom) {
      DivideContents(element, contentBytes[i]);
      continue;
    }
    if (!hasRoom) {
      if (!isEmptied) {
        components::AcceptSelectorTextValueProjection(element);
        UpdateAttributeValues(SVGElement(element), /*hasValues=*/false);
        ReconcileElementNamespaceHref(element);
        RemoveContentsInUse(element);
        budget.release(element.entity());
      }
      element.get<components::NoAttributeRoomComponent>().isEmptied = true;
      continue;
    }
    components::AcceptSelectorTextValueProjection(element);
    UpdateAttributeValues(SVGElement(element), /*hasValues=*/true);
    element.remove<components::NoAttributeRoomComponent>();
    components::UpdateAttributeRoomTag(element);
    // INVARIANT: The mark decides for each reference that finds nothing whether it is a loss, so
    // resolve all of them again.
    components::RenderingContext(registry).invalidateRenderTree();
    ReconcileElementNamespaceHref(element);
    if (!xml::XMLNode::TryCast(element).has_value()) {
      xml::XMLDocument xmlDocument = document.xmlDocument();
      (void)EnsureXMLSubtreeForSVGElement(xmlDocument, SVGElement(element));
    }
    if (DividedContentsCategory(element).has_value()) {
      ApplySvgModelContents(element);
    }
  }
  budget.clearChanged();
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLSubtree(
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas,
    bool withDescendants) {
  if (auto* renderState = documentState_->registry().ctx().find<components::RenderTreeState>()) {
    ++renderState->counters.replacedSubtreeVisits;
  }
  if (node.type() == xml::XMLNode::Type::ProcessingInstruction) {
    SyncPrologXmlStylesheet(node, rootEntityHandle());
    return std::nullopt;
  }
  if (node.type() == xml::XMLNode::Type::Document) {
    SyncDocumentPrologXmlStylesheets(node, rootEntityHandle());
    const auto rootXml = xml::XMLNode::TryCast(rootEntityHandle());
    return rootXml ? projectXMLSubtree(*rootXml, contentsReparsed, deltas, withDescendants)
                   : std::nullopt;
  }
  std::optional<ParseDiagnostic> diagnostic =
      projectXMLSubtreeContents(node, contentsReparsed, deltas, withDescendants);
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
    const xml::XMLNode& node, bool contentsReparsed, std::span<const xml::XMLSourceDelta> deltas,
    bool withDescendants) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }

  const EntityHandle handle = node.entityHandle();
  const bool isNewElement = !handle.all_of<components::ElementTypeComponent>();
  const RcString prefix(node.tagName().namespacePrefix);
  const ProjectedElement projected = EnsureProjectedElementComponents(
      handle, node, MeansSvgNamespace(handle, prefix).value_or(false));
  std::optional<ParseDiagnostic> attributeDiagnostic;
  std::optional<ParseDiagnostic> contentDiagnostic = ReserveProjectedAttributes(node);
  const bool attributesFit = !contentDiagnostic.has_value();
  if (attributesFit) {
    if (isNewElement || projected.builtTypedElement || !contentsReparsed) {
      attributeDiagnostic = projectXMLAttributes(node, projected.builtTypedElement);
    } else {
      ReconcileElementNamespaceHref(handle);
    }
    contentDiagnostic = projectXMLNodeTextAndStyle(handle, node, projected.builtTypedElement,
                                                   contentsReparsed, deltas);
  }
  // INVARIANT: The children of a new element are new too, and nothing else builds them.
  const bool goesOnWithChildren = !contentDiagnostic.has_value() || !attributesFit || isNewElement;
  FinishContents(handle, !contentDiagnostic.has_value(), contentsReparsed);
  KeepFirstDiagnostic(attributeDiagnostic, std::move(contentDiagnostic));
  if (!withDescendants || !goesOnWithChildren) {
    return attributeDiagnostic;
  }
  KeepFirstDiagnostic(attributeDiagnostic, projectXMLChildren(node, contentsReparsed, deltas));
  return attributeDiagnostic;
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
  const RcString prefix = xml::DeclaredNamespacePrefix(name).value_or(RcString());
  UpdateNamespaceMembership(node.entityHandle(), prefix);
  MarkSubtreeReplaced(node.entityHandle());
  (void)reprojectXMLSubtreeNonIncremental(node, /*contentsReparsed=*/false);
  if (!prefix.empty()) {
    ReconcileSubtreeNamespaceHrefs(node.entityHandle());
  }
}

std::optional<ParseDiagnostic> SVGDocument::reprojectAttributesNonIncremental(
    const xml::XMLNode& node, bool builtTypedElement) {
  const EntityHandle handle = node.entityHandle();
  SVGElement element(handle);
  const auto& parseBuiltElement =
      handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
  const ObserverSource source(*handle.registry());
  const std::string_view src = source.text();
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

namespace {

/// Apply the attributes of \p element that are common to all elements again, to report a value that
/// cannot be used. The element already has the state of its other attributes.
///
/// @param element Element to check.
/// @param node XML node of \p element.
std::optional<ParseDiagnostic> CheckCommonAttributes(SVGElement element, const xml::XMLNode& node) {
  std::optional<ParseDiagnostic> firstDiagnostic;
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    const std::optional<RcString> value = node.getAttribute(name);
    if (!value.has_value()) {
      continue;
    }
    std::optional<ParseDiagnostic> diagnostic =
        ApplyLoadedCommonAttribute(element, name, *value, nullptr);
    if (diagnostic.has_value() && !firstDiagnostic.has_value()) {
      diagnostic->range =
          AttributeRange(ObserverSource(*node.entityHandle().registry()).text(), node, name);
      firstDiagnostic = std::move(diagnostic);
    }
  }
  return firstDiagnostic;
}

}  // namespace

bool SVGDocument::reprojectXMLElementNonIncremental(
    const xml::XMLNode& node, bool contentsReparsed,
    std::optional<ParseDiagnostic>& firstDiagnostic) {
  const EntityHandle handle = node.entityHandle();
  const bool isNewElement = !handle.all_of<components::ElementTypeComponent>();
  const std::optional<bool> isSvgNamespace = IsInSvgNamespace(handle);
  if (!isSvgNamespace.has_value()) {
    return false;
  }
  const ProjectedElement projected =
      EnsureProjectedElementComponents(handle, node, *isSvgNamespace);
  std::optional<ParseDiagnostic> contentDiagnostic = ReserveProjectedAttributes(node);
  std::optional<ParseDiagnostic> attributeDiagnostic;
  const bool attributesFit = !contentDiagnostic.has_value();
  if (attributesFit) {
    attributeDiagnostic = isNewElement || projected.builtTypedElement || !contentsReparsed
                              ? reprojectAttributesNonIncremental(node, projected.builtTypedElement)
                              : CheckCommonAttributes(SVGElement(handle), node);
    contentDiagnostic = ProjectTextAndNewStyleNonIncremental(
        handle, node, projected.builtTypedElement || contentsReparsed);
  }
  const bool hasContents = !contentDiagnostic.has_value();
  FinishContents(handle, hasContents, contentsReparsed);
  KeepFirstDiagnostic(firstDiagnostic, std::move(attributeDiagnostic));
  KeepFirstDiagnostic(firstDiagnostic, std::move(contentDiagnostic));
  return hasContents || !attributesFit;
}

std::optional<ParseDiagnostic> SVGDocument::reprojectXMLSubtreeNonIncremental(
    const xml::XMLNode& node, bool contentsReparsed) {
  std::optional<ParseDiagnostic> firstDiagnostic;
  ForEachXMLElement(node, [&](const xml::XMLNode& element) {
    return reprojectXMLElementNonIncremental(element, contentsReparsed, firstDiagnostic);
  });
  return firstDiagnostic;
}

}  // namespace donner::svg
