#include "donner/svg/SVGDocument.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "donner/base/Utils.h"
#include "donner/base/element/ElementTraversalGenerators.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLSourceStore.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/ElementAttributeApply.h"
#include "donner/svg/ElementAttributeEdit.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/ElementText.h"
#include "donner/svg/FilterElements.h"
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

/// Payload bytes of the attributes of \p node, and of \p added if it gets them.
std::optional<std::size_t> AttributePayloadBytes(const xml::XMLNode& node,
                                                 std::span<const xml::XMLNewAttribute> added = {}) {
  std::size_t sourceBytes = 0;
  std::size_t opaqueDataBytes = 0;
  std::size_t attributeCount = added.size();
  for (const xml::XMLNewAttribute& attribute : added) {
    if (!CheckedAddProjectionSize(sourceBytes, attribute.name.namespacePrefix.size()) ||
        !CheckedAddProjectionSize(sourceBytes, attribute.name.name.size()) ||
        !CheckedAddProjectionSize(sourceBytes, attribute.value.size())) {
      return std::nullopt;
    }
  }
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
    // INVARIANT: Build no candidate for `transform`. Its value is in TransformComponent, which this
    // copy of the style does not have.
    return std::nullopt;
  }
  components::StyleComponent candidate;
  if (const auto* existing = element.entityHandle().try_get<components::StyleComponent>()) {
    candidate = *existing;
  }
  if (attrName == "style") {
    return candidate.setStyle(newValue) ? std::optional(std::move(candidate)) : std::nullopt;
  }
  // INVARIANT: Pass an empty handle, or this check changes the components of the element.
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
  const std::optional<std::size_t> prospectiveBytes =
      ProspectiveAttributePayloadBytes(element, name, newValue);
  auto& budget =
      element.entityHandle().registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const Entity entity = element.entityHandle().entity();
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

/// Like \ref CheckAttributePayloadBudget, for an element that is not in the source. Its attribute
/// text is not reserved, so only the values whose parsed form is reserved can be refused.
std::optional<ParseDiagnostic> CheckStylePayloadBudget(const SVGElement& element,
                                                       const xml::XMLQualifiedNameRef& name,
                                                       std::string_view newValue) {
  if (name != xml::XMLQualifiedNameRef("style") && name != xml::XMLQualifiedNameRef("mask")) {
    return std::nullopt;
  }
  const EntityHandle handle = element.entityHandle();
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> styleBytes =
      ProspectiveStylePayloadBytes(element, name, newValue);
  if (!styleBytes ||
      FitsCombinedAttributeAndStylePayload(budget, handle.entity(), std::nullopt, *styleBytes)) {
    return std::nullopt;
  }
  budget.recordRejection();
  return ParseDiagnostic::Error("Style attribute exceeds the document parsed-payload budget",
                                FallbackRange());
}

/// The result of an edit that was refused before it changed anything.
xml::ApplySourceEditResult RefusedEdit(ParseDiagnostic diagnostic) {
  xml::ApplySourceEditResult result;
  result.scope = xml::ReparseScope::ElementSubtree;
  result.diagnostic = std::move(diagnostic);
  return result;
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

std::optional<ParseDiagnostic> ReserveProjectedAttributesForAttributeSet(
    const SVGElement& element, const xml::XMLNode& node, const xml::XMLQualifiedNameRef& name,
    std::string_view value) {
  const EntityHandle handle = element.entityHandle();
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  const std::optional<std::size_t> bytes = AttributePayloadBytes(node);
  if (!bytes.has_value()) {
    budget.recordRejection();
    return ParseDiagnostic::Error("Attributes exceed the document parsed-payload budget",
                                  node.getNodeLocation().value_or(FallbackRange()));
  }
  using Budget = components::ParsedPayloadResourceBudget;
  if (budget.canReserve(handle.entity(), *bytes, Budget::Category::Attribute)) {
    (void)budget.reserve(handle.entity(), *bytes, Budget::Category::Attribute);
    return std::nullopt;
  }
  // INVARIANT: Reserve the smaller style first. Both count toward one budget, and the longer
  // attribute can fit only after the bytes of the old style are free.
  const std::optional<std::size_t> nextStyleBytes =
      ProspectiveStylePayloadBytes(element, name, value);
  const std::size_t prevStyleBytes =
      budget.reservedBytes(handle.entity(), Budget::Category::StylePayload);
  if (nextStyleBytes.has_value() && *nextStyleBytes < prevStyleBytes &&
      FitsCombinedAttributeAndStylePayload(budget, handle.entity(), bytes, *nextStyleBytes)) {
    (void)budget.reserve(handle.entity(), *nextStyleBytes, Budget::Category::StylePayload);
    if (budget.reserve(handle.entity(), *bytes, Budget::Category::Attribute)) {
      return std::nullopt;
    }
  }
  budget.recordRejection();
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

SourceRange MutationRange(std::string_view source, const xml::XMLMutation& mutation) {
  if (!mutation.attributeName.name.empty()) {
    std::optional<SourceRange> attributeRange =
        mutation.node.getAttributeLocation(source, mutation.attributeName);
    if (attributeRange.has_value()) {
      return *attributeRange;
    }
  }

  return mutation.node.getNodeLocation().value_or(
      SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)});
}

/// The element whose text a NodeValueChanged mutation edits: the mutated element itself, or the
/// parent element of a mutated text or CDATA node.
std::optional<xml::XMLNode> NodeValueMutationElement(const xml::XMLMutation& mutation) {
  if (mutation.node.type() == xml::XMLNode::Type::Element) {
    return mutation.node;
  }
  if (mutation.node.type() == xml::XMLNode::Type::Data ||
      mutation.node.type() == xml::XMLNode::Type::CData) {
    return mutation.node.parentElement();
  }
  return std::nullopt;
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

/// Drop the XML text nodes of \p handle after \p result replaced all of its content with one text,
/// or with nothing if \p emptied.
/// @return Whether the mutations of \p result still have to be applied.
bool DropReplacedText(EntityHandle handle, const xml::ApplySourceEditResult& result, bool emptied) {
  const bool storesText =
      handle.all_of<components::TextComponent>() || IsDescriptiveElement(handle) ||
      handle.get<components::ElementTypeComponent>().type() == ElementType::Style;
  if (storesText) {
    return true;
  }
  if (emptied && result.applied) {
    components::ResetSelectorTextContent(handle);
  }
  return !emptied;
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

std::optional<EntityHandle> TextElementHandleForNodeValueMutation(
    const xml::XMLMutation& mutation) {
  if (std::optional<xml::XMLNode> element = NodeValueMutationElement(mutation)) {
    return element->entityHandle();
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ProjectTextValue(EntityHandle handle, std::string_view source,
                                                const xml::XMLMutation& mutation) {
  const RcString& value = *mutation.value;
  const std::optional<std::size_t> projectedBytes = ProjectedContentBytes(value.size(), 1);
  auto& budget = handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>();
  if (!projectedBytes.has_value() ||
      !budget.reserve(handle.entity(), *projectedBytes,
                      components::ParsedPayloadResourceBudget::Category::ProjectedText)) {
    if (!projectedBytes.has_value()) {
      budget.recordRejection();
    }
    return ParseDiagnostic::Error("Text content exceeds the document parsed-payload budget",
                                  MutationRange(source, mutation));
  }
  auto& text = handle.get<components::TextComponent>();
  text.text = value;
  text.textChunks.clear();
  text.textChunks.emplace_back(value);
  (void)components::InvalidateTextLayout(handle);
  return std::nullopt;
}

std::optional<ParseDiagnostic> ApplyStylesheetValueChanged(
    EntityHandle stylesheet, const xml::XMLNode& node,
    std::span<const xml::XMLSourceDelta> deltas) {
  bool narrowed = false;
  if (auto diagnostic = ProjectStyleContents(stylesheet, node, deltas, &narrowed)) {
    return diagnostic;
  }
  if (!narrowed) {
    MarkStylesheetChanged(stylesheet);
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ProjectTextContents(EntityHandle handle, const xml::XMLNode& node);

std::optional<ParseDiagnostic> ApplyTextValueChanged(EntityHandle handle, std::string_view source,
                                                     const xml::XMLMutation& mutation) {
  if (mutation.node.type() == xml::XMLNode::Type::Element) {
    return ProjectTextValue(handle, source, mutation);
  }
  // INVARIANT: Read all of the text again. The changed value is only one text node, and the element
  // can have others.
  if (auto diagnostic = ProjectTextContents(handle, *mutation.node.parentElement())) {
    return diagnostic;
  }
  (void)components::InvalidateTextLayout(handle);
  return std::nullopt;
}

/// Whether \p handle has a stylesheet. A `<style>` that has none yet gets one, because the parser
/// stores nothing for an empty `<style>`. An `<svg>` has the user agent stylesheet.
bool EnsureStylesheet(EntityHandle handle) {
  const auto* type = handle.try_get<components::ElementTypeComponent>();
  if (type != nullptr && type->type() == ElementType::Style) {
    (void)components::GetOrCreateStylesheet(handle);
  }
  return handle.all_of<components::StylesheetComponent>();
}

bool IsIgnoredValueNodeType(xml::XMLNode::Type type) {
  return type == xml::XMLNode::Type::Comment || type == xml::XMLNode::Type::ProcessingInstruction ||
         type == xml::XMLNode::Type::DocType;
}

std::optional<xml::XMLNode> ResolveStyleNodeForValueMutation(const xml::XMLNode& node) {
  if (node.type() == xml::XMLNode::Type::Element) {
    return node;
  }
  if (node.type() == xml::XMLNode::Type::Data || node.type() == xml::XMLNode::Type::CData) {
    return node.parentElement();
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ApplyNodeValueChanged(std::string_view source,
                                                     const xml::XMLMutation& mutation,
                                                     std::span<const xml::XMLSourceDelta> deltas) {
  if (!mutation.value.has_value()) {
    return ParseDiagnostic::Error("XML NodeValueChanged mutation is missing a value",
                                  MutationRange(source, mutation));
  }
  if (IsIgnoredValueNodeType(mutation.node.type())) {
    return std::nullopt;
  }

  std::optional<EntityHandle> targetHandle = TextElementHandleForNodeValueMutation(mutation);
  if (!targetHandle.has_value() || !*targetHandle) {
    return ParseDiagnostic::Error(
        "XML NodeValueChanged mutation target is not SVG text or style content",
        MutationRange(source, mutation));
  }
  if (targetHandle->all_of<components::TextComponent>()) {
    return ApplyTextValueChanged(*targetHandle, source, mutation);
  }
  const auto* type = targetHandle->try_get<components::ElementTypeComponent>();
  if (type != nullptr && type->type() == ElementType::Script) {
    // INVARIANT: The text of a script is stored only in the XML tree, which already has the edit.
    return std::nullopt;
  }
  std::optional<xml::XMLNode> targetNode = ResolveStyleNodeForValueMutation(mutation.node);
  if (EnsureStylesheet(*targetHandle) && targetNode.has_value()) {
    return ApplyStylesheetValueChanged(*targetHandle, *targetNode, deltas);
  }
  return ParseDiagnostic::Error(
      "XML NodeValueChanged mutation target is not SVG text or style content",
      MutationRange(source, mutation));
}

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

void ReconcilePaintHref(EntityHandle handle, ElementType type,
                        const std::optional<RcString>& nonEmptyHref) {
  if (type == ElementType::LinearGradient || type == ElementType::RadialGradient) {
    if (auto* gradient = handle.try_get<components::GradientComponent>()) {
      gradient->href = nonEmptyHref;
      components::ShadowTreeSystem().teardownInstances(handle);
      handle.remove<components::ComputedShadowTreeComponent>();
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
  if (IsFilterElementFamily(elementType)) {
    if (elementType == ElementType::FeImage) {
      ReconcileImageComponentHref(handle, href, /*removeWhenEmpty=*/true);
    }
    details::ReconcileFilterElementHref(handle, href);
    return;
  }
  if (elementType == ElementType::Use) {
    RetargetUseFromAttributes(handle);
    return;
  }
  ReconcilePaintHref(handle, elementType, nonEmptyHref);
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

ProjectedElement EnsureProjectedElementComponents(EntityHandle handle, const xml::XMLNode& node) {
  const ProjectedElement projected = BuildProjectedElement(handle, node);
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

/// The source and the text of an element before an edit that may leave both as they are.
struct ContentsBeforeEdit {
  std::string source;    ///< Source of the document.
  RcString textContent;  ///< Text of the element, which can differ from the source.

  /// Read the source \p documentSource and the text of \p element.
  ContentsBeforeEdit(std::string_view documentSource, const SVGElement& element)
      : source(documentSource), textContent(element.textContent()) {}
};

/// Whether \p intent replaces a part of \p source with the same bytes.
bool KeepsSource(std::string_view source, const xml::XMLEditIntent& intent) {
  const std::optional<std::size_t> start = intent.range.start.offset;
  const std::optional<std::size_t> end = intent.range.end.offset;
  return start && end && *start <= *end && *end <= source.size() &&
         source.substr(*start, *end - *start) == intent.replacement;
}

/// Whether no edit in \p edits changes the length of the text.
bool KeepLength(std::span<const xml::XMLTextSpanEdit> edits) {
  return std::ranges::all_of(edits, [](const xml::XMLTextSpanEdit& edit) {
    return edit.startOffset <= edit.endOffset &&
           edit.endOffset - edit.startOffset == edit.replacement.size();
  });
}

/// Whether a source edit inside \p element with \p result changed the document, which has the
/// source \p source now, also if the edit stopped halfway. An edit that keeps the source can still
/// replace text that is only in the document.
bool HasChangedContents(std::string_view source, const SVGElement& element,
                        const xml::ApplySourceEditResult& result,
                        const std::optional<ContentsBeforeEdit>& before) {
  if (result.sourceDeltas.empty()) {
    return false;
  }
  return !before || before->source != source || before->textContent != element.textContent();
}

xml::XMLNode EnsureXMLSubtreeForSVGElement(xml::XMLDocument& document, const SVGElement& element) {
  std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(element.entityHandle());
  const bool createMissingDescendants = !node.has_value();
  if (!node.has_value()) {
    node = xml::XMLNode::CreateElementNodeOn(document, element.entityHandle(), element.tagName());
  }

  for (std::optional<SVGElement> child = element.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (createMissingDescendants || xml::XMLNode::TryCast(child->entityHandle()).has_value()) {
      (void)EnsureXMLSubtreeForSVGElement(document, *child);
    }
  }

  return *node;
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
  bool foundContentChild = false;
  const std::size_t maximumChunks =
      handle.registry()->ctx().get<components::SVGDocumentContext>().maximumContentProjectionChunks;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      foundContentChild = true;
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
  if (!foundContentChild) {
    if (const std::optional<RcString> value = node.value(); value.has_value()) {
      contentBytes = value->size();
      if (!value->empty()) {
        ++chunkCount;
      }
    }
  }
  if (chunkCount > maximumChunks) {
    ResetOverLimitTextComponent(handle, node);
    return ParseDiagnostic::Error("Text content has too many chunks",
                                  node.getNodeLocation().value_or(FallbackRange()));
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
  if (!foundContentChild) {
    const RcString value = node.value().value_or(RcString(""));
    text.text = value;
    if (!value.empty()) {
      text.appendToLastChunk(value);
    }
  }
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

/// Read the child text content of \p node. Text inside other children, such as elements, is not
/// part of it. Without a text child, the text is the value of \p node: a source edit stores text
/// only there if the element was emptied before.
ProjectedStyleContents ReadStyleProjection(const xml::XMLNode& node, std::size_t contentBytes) {
  std::string combined;
  combined.reserve(contentBytes);
  components::StylesheetSourceMap sourceMap;
  bool foundTextChild = false;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      foundTextChild = true;
      if (std::optional<RcString> value = child->value()) {
        const std::size_t cssStartOffset = combined.size();
        combined += *value;
        std::optional<SourceRange> childValueLocation = child->getValueLocation();
        if (!childValueLocation.has_value() && child->type() == xml::XMLNode::Type::Data) {
          childValueLocation = child->getNodeLocation();
        }

        AddProjectedSourceSegment(sourceMap, childValueLocation, cssStartOffset, value->size());
      }
    }
  }

  if (!foundTextChild) {
    combined = node.value().value_or(RcString(""));
    // INVARIANT: Keep the source range of the value, or the editor cannot find the rules in the
    // source.
    AddProjectedSourceSegment(sourceMap, node.getValueLocation(), 0, combined.size());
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

/// The stylesheet of \p handle if its contents are CSS. When \p releaseIfNonCss is true, a
/// non-CSS `<style>` releases any previous stylesheet budget reservation.
components::StylesheetComponent* FindCssStylesheet(EntityHandle handle, bool releaseIfNonCss) {
  if (!handle.all_of<components::ElementTypeComponent>() ||
      handle.get<components::ElementTypeComponent>().type() != ElementType::Style) {
    return nullptr;
  }

  auto* stylesheet = handle.try_get<components::StylesheetComponent>();
  if (stylesheet != nullptr && !stylesheet->isCssType()) {
    if (releaseIfNonCss) {
      (void)handle.registry()->ctx().get<components::ParsedPayloadResourceBudget>().reserve(
          handle.entity(), 0, components::ParsedPayloadResourceBudget::Category::Stylesheet);
    }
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
    return counts.error();
  }
  const auto [contentBytes, chunkCount] = counts.result();
  const std::optional<std::size_t> projectedSourceBytes =
      ProjectedContentBytes(contentBytes, chunkCount);
  const std::optional<std::size_t> preflightBytes =
      projectedSourceBytes.has_value()
          ? components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(
                contentBytes, *projectedSourceBytes)
          : std::nullopt;
  if (!preflightBytes.has_value() ||
      !budget.canReserve(handle.entity(), *preflightBytes,
                         components::ParsedPayloadResourceBudget::Category::Stylesheet)) {
    budget.recordRejection();
    return StylesheetBudgetError(node);
  }

  ProjectedStyleContents contents = ReadStyleProjection(node, contentBytes);
  contents.sourceBytes = *projectedSourceBytes;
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
  auto& context = handle.registry()->ctx();
  auto& budget = context.get<components::ParsedPayloadResourceBudget>();
  const auto counts = CountStyleProjection(
      node, context.get<components::SVGDocumentContext>().maximumContentProjectionChunks);
  if (counts.hasError()) {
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
    return StylesheetBudgetError(node);
  }

  std::string rawText;
  rawText.reserve(contentBytes);
  for (std::optional<xml::XMLNode> child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      if (const std::optional<RcString> value = child->value()) {
        rawText.append(value->data(), value->size());
      }
    }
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

/// Apply a source edit to the stylesheet of \p handle. Only the edited rules are parsed again if
/// \p deltas allow it.
std::optional<ParseDiagnostic> ProjectStyleContents(EntityHandle handle, const xml::XMLNode& node,
                                                    std::span<const xml::XMLSourceDelta> deltas,
                                                    bool* narrowed) {
  components::StylesheetComponent* stylesheet =
      FindCssStylesheet(handle, /*releaseIfNonCss=*/false);
  if (stylesheet == nullptr) {
    return MaybeSyncNonCssStylesheet(handle, node);
  }
  auto contents = ReadStyleWithinLimits(handle, node);
  if (contents.hasError()) {
    return contents.error();
  }

  const std::size_t sourceBytes = contents.result().sourceBytes;
  components::StylesheetComponent projected = stylesheet->withoutContents();
  const auto changed =
      ParseProjectedStylesheet(projected, *stylesheet, std::move(contents.result()), deltas);
  // INVARIANT: Keep a disabled stylesheet disabled if its text is the same. An edit elsewhere, such
  // as an `xmlns` edit on an ancestor, also gets here.
  projected.disabled = stylesheet->disabled && projected.text == stylesheet->text;
  if (auto diagnostic = ReserveStylesheet(handle, node, sourceBytes, projected)) {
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
  components::StylesheetComponent* stylesheet = FindCssStylesheet(handle, /*releaseIfNonCss=*/true);
  if (stylesheet == nullptr) {
    return std::nullopt;
  }
  auto contents = ReadStyleWithinLimits(handle, node);
  if (contents.hasError()) {
    return contents.error();
  }

  components::StylesheetComponent projected = stylesheet->withoutContents();
  projected.parseStylesheet(std::string_view(contents.result().text),
                            std::move(contents.result().map));
  if (auto diagnostic = ReserveStylesheet(handle, node, contents.result().sourceBytes, projected)) {
    return diagnostic;
  }
  *stylesheet = std::move(projected);
  return std::nullopt;
}

bool IsAttributeMutation(xml::XMLMutation::Kind kind) {
  return kind == xml::XMLMutation::Kind::AttributeSet ||
         kind == xml::XMLMutation::Kind::AttributeRemoved;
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
    components::NodeLifetimeCollector::Collect(state.registry());
  }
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
  // INVARIANT: Take the source store holder now, while no other thread can reach the registry.
  // source() uses it without document access.
  if (const auto* xmlContext = registry.ctx().find<xml::components::XMLDocumentContext>()) {
    documentState_->setSourceStoreHolder(xmlContext->sourceStoreHolder);
  }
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
  treeMutations.isWhitespaceText = components::TreeMutation::IsWhitespaceText;
  // INVARIANT: Capture a weak pointer. The registry owns this callback, so a strong one would keep
  // the document alive forever.
  treeMutations.directChange = [weakState = std::weak_ptr<DocumentState>(documentState_)](
                                   const std::function<void()>& change,
                                   const xml::XMLMutation& mutation) {
    if (SVGDocumentHandle state = weakState.lock()) {
      SVGDocument(std::move(state)).applyDirectXMLChange(change, mutation);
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

/**
 * The store currently in \p state's source store holder, or null for a document without source
 * text. It reads the holder on every call, so it finds a store that xml::XMLDocument::setSource
 * installed after the document was built.
 *
 * @param state Document whose source store to find.
 */
const xml::XMLSourceStore* CurrentSourceStore(const DocumentState& state) {
  const std::shared_ptr<xml::components::XMLSourceStoreHolder>& holder = state.sourceStoreHolder();
  return holder != nullptr ? holder->store.get() : nullptr;
}

}  // namespace

// INVARIANT: Read the store through DocumentState here and in the next two functions, not through
// the registry context. Another thread with write access can change that at the same time.
bool SVGDocument::hasSourceStore() const {
  return CurrentSourceStore(*documentState_) != nullptr;
}

std::string_view SVGDocument::source() const {
  const xml::XMLSourceStore* store = CurrentSourceStore(*documentState_);
  return store != nullptr ? store->source() : std::string_view();
}

std::uint64_t SVGDocument::sourceVersion() const {
  const xml::XMLSourceStore* store = CurrentSourceStore(*documentState_);
  return store != nullptr ? store->sourceVersion() : 0;
}

namespace {

std::optional<xml::XMLNode> FindEmptiedElementAtOffset(xml::XMLDocument& document,
                                                       std::size_t offset) {
  std::optional<xml::XMLNode> node = document.nodeAtSourceOffset(offset);
  if (node &&
      (node->type() == xml::XMLNode::Type::Data || node->type() == xml::XMLNode::Type::CData)) {
    node = node->parentElement();
  }
  if (!node || node->type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }
  const std::optional<SourceRange> valueLoc = node->getValueLocation();
  if (!valueLoc || valueLoc->start.offset != offset ||
      valueLoc->start.offset != valueLoc->end.offset) {
    return std::nullopt;
  }
  return node;
}

void ClearEmptiedElementValueOnPartialDelete(xml::XMLDocument& document,
                                             const xml::XMLEditIntent& intent,
                                             const xml::ApplySourceEditResult& result) {
  const std::optional<std::size_t> offset = intent.range.start.offset;
  if (!result.applied || !result.diagnostic || !offset || !intent.replacement.empty()) {
    return;
  }
  if (std::optional<xml::XMLNode> node = FindEmptiedElementAtOffset(document, *offset)) {
    details::ReplaceContentWithText(node->entityHandle(), RcString());
  }
}

}  // namespace

xml::ApplySourceEditResult SVGDocument::applySourceEdit(const xml::XMLEditIntent& intent) {
  if (!documentState_->registry().ctx().contains<xml::components::XMLDocumentContext>()) {
    xml::ApplySourceEditResult result;
    result.diagnostic = ParseDiagnostic::Error(
        "Cannot apply source edit to SVGDocument without XML source text", intent.range);
    return result;
  }

  // INVARIANT: Hold write access for the whole edit, or another thread can see a part of it.
  DocumentMutationBatch mutation(*documentState_);

  xml::ApplySourceEditResult result;
  {
    // INVARIANT: Keep the removed nodes until the mutations are applied, which still refer to them.
    // XMLDocument::applySourceEdit() keeps them only until it returns.
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
    std::optional<ContentsBeforeEdit> before;
    if (KeepsSource(source(), intent)) {
      before.emplace(source(), svgElement());
    }
    xml::XMLDocument document = xmlDocument();
    result = document.applySourceEdit(intent);
    ClearEmptiedElementValueOnPartialDelete(document, intent, result);
    applyXMLMutations(result, true);
    if (HasChangedContents(source(), svgElement(), result, before)) {
      mutation.access().bumpMutationRevision();
    }
  }
  components::NodeLifetimeCollector::Collect(documentState_->registry());

  return result;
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
  return element == ancestor || AncestorCount(element.entityHandle(), ancestor.entityHandle());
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

/// \p node, or the first sibling after it that is in the source.
std::optional<xml::XMLNode> FirstInSource(std::optional<xml::XMLNode> node) {
  while (node && !HasSourceLocation(node->entityHandle())) {
    node = node->nextSibling();
  }
  return node;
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

/// The attribute that declares \p prefix, or the default namespace if it is empty.
xml::XMLQualifiedName NamespaceDeclarationName(const RcString& prefix) {
  const RcString xmlns("xmlns");
  return prefix.empty() ? xml::XMLQualifiedName(xmlns) : xml::XMLQualifiedName(xmlns, prefix);
}

/// A declaration of \p prefix, or of the default namespace if it is empty.
xml::XMLNewAttribute NamespaceDeclaration(const RcString& prefix, const RcString& uri) {
  return {.name = NamespaceDeclarationName(prefix), .value = uri};
}

/// The prefixes that mean the SVG namespace at \p node. The default namespace has an empty prefix.
/// Reads each attribute of \p node and its ancestors once.
std::set<RcString> SvgPrefixesAt(const xml::XMLNode& node) {
  std::set<RcString> declared;
  std::set<RcString> svgPrefixes;
  for (std::optional<xml::XMLNode> element = node; element; element = element->parentElement()) {
    for (const xml::XMLQualifiedNameRef& attribute : element->attributes()) {
      if (!IsNamespaceDeclaration(attribute)) {
        continue;
      }
      const RcString prefix =
          attribute.namespacePrefix.empty() ? RcString() : RcString(attribute.name);
      if (declared.insert(prefix).second &&
          element->getAttribute(attribute) == xml::components::kSvgNamespaceUri) {
        svgPrefixes.insert(prefix);
      }
    }
  }
  return svgPrefixes;
}

/**
 * Keeps the SVG elements of a subtree in the SVG namespace while the subtree is inserted into the
 * source, where only the names and the declarations in the text decide the namespace.
 *
 * An element without source text gets a prefix that means the SVG namespace at the new place. If
 * there is none, it gets no prefix and declares the default namespace. A subtree that moves within
 * the source keeps its text, so its root declares the prefixes that lose their meaning.
 *
 * The constructor only plans the changes, so that their cost does not grow with the number of
 * declarations times the size of the document.
 */
class InsertedSvgNames {
public:
  /**
   * Plan the changes in \p root.
   *
   * @param parent Element in the source that will receive \p root as a child.
   * @param root Subtree to insert. If it has no source text, it must not have a parent.
   */
  InsertedSvgNames(const xml::XMLNode& parent, const xml::XMLNode& root)
      : root_(root),
        isMove_(HasSourceLocation(root.entityHandle())),
        parentPrefixes_(SvgPrefixesAt(parent)) {
    if (isMove_) {
      planMove();
      return;
    }
    const RcString& parentPrefix = parent.tagName().namespacePrefix;
    if (parentPrefixes_.contains(parentPrefix)) {
      preferredPrefix_ = parentPrefix;
    } else if (!parentPrefixes_.empty()) {
      preferredPrefix_ = *parentPrefixes_.begin();
    }
    forEachElement([this](const xml::XMLNode& node) { planNewElement(node); });
  }

  /// Whether the elements that get a declaration fit into the payload limit with it.
  bool fitsPayloadLimit() const {
    if (declarations_.empty()) {
      return true;
    }
    using Budget = components::ParsedPayloadResourceBudget;
    const auto& budget = root_.entityHandle().registry()->ctx().get<Budget>();
    const Entity firstEntity = declarations_.front().node.entityHandle().entity();
    std::size_t total = budget.reservedBytes(firstEntity, Budget::Category::Attribute);
    for (const Declarations& entry : declarations_) {
      const std::optional<std::size_t> bytes = AttributePayloadBytes(entry.node, entry.attributes);
      const std::size_t reserved =
          budget.reservedBytes(entry.node.entityHandle().entity(), Budget::Category::Attribute);
      if (!bytes || !CheckedAddProjectionSize(total, *bytes - std::min(*bytes, reserved))) {
        return false;
      }
    }
    return budget.canReserve(firstEntity, total, Budget::Category::Attribute);
  }

  /// Change the names and declarations of a subtree without source text.
  void apply() {
    for (const Rename& rename : renames_) {
      setTagName(rename.node, rename.newName);
    }
    if (!isMove_) {
      for (Declarations& entry : declarations_) {
        for (const xml::XMLNewAttribute& attribute : entry.attributes) {
          entry.node.setAttribute(attribute.name, attribute.value);
        }
      }
    }
  }

  /// Undo \ref apply.
  void restore() {
    for (const Rename& rename : renames_) {
      setTagName(rename.node, rename.oldName);
    }
    if (!isMove_) {
      for (Declarations& entry : declarations_) {
        for (const xml::XMLNewAttribute& attribute : entry.attributes) {
          entry.node.removeAttribute(attribute.name);
        }
      }
    }
  }

  /// The declarations that the root needs if it moves within the source.
  std::span<const xml::XMLNewAttribute> movedRootDeclarations() const UTILS_LIFETIME_BOUND {
    return isMove_ && !declarations_.empty()
               ? std::span<const xml::XMLNewAttribute>(declarations_.front().attributes)
               : std::span<const xml::XMLNewAttribute>();
  }

private:
  struct Rename {
    xml::XMLNode node;
    xml::XMLQualifiedName oldName;
    xml::XMLQualifiedName newName;
  };

  struct Declarations {
    xml::XMLNode node;
    std::vector<xml::XMLNewAttribute> attributes;
  };

  /// Visit the elements of the subtree in document order.
  template <typename Visitor>
  void forEachElement(const Visitor& visit) const {
    donner::components::ForAllChildrenRecursive(
        root_.entityHandle(), [&visit](EntityHandle handle) {
          const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(handle);
          if (node && node->type() == xml::XMLNode::Type::Element) {
            visit(*node);
          }
        });
  }

  /// Whether \p node is in the SVG namespace, or `std::nullopt` if it has no SVG element.
  static std::optional<bool> isInSvgNamespace(const xml::XMLNode& node) {
    const auto* type = node.entityHandle().try_get<components::ElementTypeComponent>();
    return type != nullptr ? std::make_optional(type->inSvgNamespace()) : std::nullopt;
  }

  void planMove() {
    std::set<RcString> lostPrefixes;
    forEachElement([&](const xml::XMLNode& node) {
      const RcString& prefix = node.tagName().namespacePrefix;
      if (isInSvgNamespace(node) == true && !parentPrefixes_.contains(prefix)) {
        lostPrefixes.insert(prefix);
      }
    });
    if (lostPrefixes.empty()) {
      return;
    }
    const std::set<RcString> rootPrefixes = SvgPrefixesAt(root_);
    std::vector<xml::XMLNewAttribute> attributes;
    for (const RcString& prefix : lostPrefixes) {
      const xml::XMLQualifiedName name = NamespaceDeclarationName(prefix);
      if (rootPrefixes.contains(prefix) && !root_.hasAttribute(name)) {
        attributes.push_back(
            NamespaceDeclaration(prefix, RcString(xml::components::kSvgNamespaceUri)));
      }
    }
    if (!attributes.empty()) {
      declarations_.push_back({.node = root_, .attributes = std::move(attributes)});
    }
  }

  void planNewElement(const xml::XMLNode& node) {
    std::optional<RcString> defaultUri = node.getAttribute("xmlns");
    if (!defaultUri) {
      defaultUri = plannedParentDefault(node);
    }
    const std::optional<xml::XMLNewAttribute> added = plannedDeclaration(node, defaultUri);
    if (added) {
      declarations_.push_back(
          {.node = node, .attributes = std::vector<xml::XMLNewAttribute>{*added}});
      if (added->name.namespacePrefix.empty()) {
        defaultUri = added->value;
      }
    }
    if (defaultUri) {
      defaultUris_.emplace(node.entityHandle().entity(), *defaultUri);
    }
  }

  /// Default namespace that the parent of \p node will have from a declaration in the subtree.
  std::optional<RcString> plannedParentDefault(const xml::XMLNode& node) const {
    const std::optional<xml::XMLNode> parent = node.parentElement();
    const auto it =
        parent ? defaultUris_.find(parent->entityHandle().entity()) : defaultUris_.end();
    return it != defaultUris_.end() ? std::make_optional(it->second) : std::nullopt;
  }

  /// Whether the default namespace is the SVG namespace after the change, where \p defaultUri is
  /// the one that the subtree declares, if any.
  bool isSvgDefault(const std::optional<RcString>& defaultUri) const {
    return defaultUri ? *defaultUri == xml::components::kSvgNamespaceUri
                      : parentPrefixes_.contains(RcString());
  }

  /// Plan the name of \p node, where \p defaultUri is the default namespace if the subtree declares
  /// one. An element without an SVG element keeps its name, which can mean another namespace at the
  /// new place.
  /// @return The namespace that \p node has to declare, if any.
  std::optional<xml::XMLNewAttribute> plannedDeclaration(
      const xml::XMLNode& node, const std::optional<RcString>& defaultUri) {
    const std::optional<bool> inSvgNamespace = isInSvgNamespace(node);
    if (!inSvgNamespace) {
      return std::nullopt;
    }
    return *inSvgNamespace ? planSvgName(node, defaultUri) : foreignDefault(node, defaultUri);
  }

  /// Give \p node a prefix that means the SVG namespace, or no prefix if there is none. An element
  /// that declares another default namespace itself keeps its name and declares its prefix.
  /// @return The namespace that \p node has to declare, if any.
  std::optional<xml::XMLNewAttribute> planSvgName(const xml::XMLNode& node,
                                                  const std::optional<RcString>& defaultUri) {
    const xml::XMLQualifiedName oldName = node.tagName();
    for (const RcString& prefix : {oldName.namespacePrefix, RcString(), preferredPrefix_}) {
      const std::optional<RcString> uri =
          prefix.empty() ? defaultUri : node.getNamespaceUri(prefix);
      if (uri ? *uri == xml::components::kSvgNamespaceUri : parentPrefixes_.contains(prefix)) {
        planRename(node, oldName, prefix);
        return std::nullopt;
      }
    }
    const RcString prefix = node.hasAttribute("xmlns") ? oldName.namespacePrefix : RcString();
    if (node.hasAttribute(NamespaceDeclarationName(prefix))) {
      return std::nullopt;
    }
    planRename(node, oldName, prefix);
    return NamespaceDeclaration(prefix, RcString(xml::components::kSvgNamespaceUri));
  }

  /// The default namespace that \p node, which is not in the SVG namespace, has to declare because
  /// the default namespace above it would move it there.
  std::optional<xml::XMLNewAttribute> foreignDefault(
      const xml::XMLNode& node, const std::optional<RcString>& defaultUri) const {
    if (!node.tagName().namespacePrefix.empty() || !isSvgDefault(defaultUri)) {
      return std::nullopt;
    }
    const RcString currentUri = node.getNamespaceUri(RcString()).value_or(RcString());
    return currentUri != xml::components::kSvgNamespaceUri
               ? std::make_optional(NamespaceDeclaration(RcString(), currentUri))
               : std::nullopt;
  }

  void planRename(const xml::XMLNode& node, const xml::XMLQualifiedName& oldName,
                  const RcString& prefix) {
    if (prefix != oldName.namespacePrefix) {
      renames_.push_back({.node = node,
                          .oldName = oldName,
                          .newName = xml::XMLQualifiedName(prefix, oldName.name)});
    }
  }

  static void setTagName(const xml::XMLNode& node, const xml::XMLQualifiedName& name) {
    node.entityHandle().get<donner::components::TreeComponent>().setTagName(name);
  }

  xml::XMLNode root_;
  bool isMove_;
  std::set<RcString> parentPrefixes_;  //!< Prefixes that mean the SVG namespace at the parent.
  RcString preferredPrefix_;           //!< One of \ref parentPrefixes_, if there is any.
  std::unordered_map<Entity, RcString> defaultUris_;  //!< Default namespaces after the change.
  std::vector<Rename> renames_;
  std::vector<Declarations> declarations_;
};

/// Insert \p node into the source of \p document and keep its SVG elements in the SVG namespace. A
/// refused insertion changes nothing.
xml::ApplySourceEditResult InsertNodeWithSvgNames(xml::XMLDocument document,
                                                  const xml::XMLNode& parent,
                                                  const xml::XMLNode& node,
                                                  const std::optional<xml::XMLNode>& reference) {
  InsertedSvgNames names(parent, node);
  if (!names.fitsPayloadLimit()) {
    node.entityHandle()
        .registry()
        ->ctx()
        .get<components::ParsedPayloadResourceBudget>()
        .recordRejection();
    return RefusedEdit(
        ParseDiagnostic::Error("Namespace declarations exceed the document parsed-payload budget",
                               parent.getNodeLocation().value_or(FallbackRange())));
  }
  names.apply();
  const std::span<const xml::XMLNewAttribute> declarations = names.movedRootDeclarations();
  xml::ApplySourceEditResult result =
      declarations.empty() ? document.insertNode(parent, node, reference)
                           : document.moveNode(parent, node, reference, declarations);
  if (!result.applied) {
    names.restore();
  }
  return result;
}

}  // namespace

bool SVGDocument::IsInSource(EntityHandle handle) {
  return HasSourceLocation(handle);
}

bool SVGDocument::prepareInsertionOutsideSource(const SVGElement& parent, const SVGElement& element,
                                                const std::optional<SVGElement>& referenceElement) {
  if (!hasSourceStore() || !xml::XMLNode::TryCast(parent.handle_)) {
    return true;
  }
  if (InsertionError(parent, element, referenceElement) != nullptr) {
    return false;
  }
  if (IsInSource(element.handle_) && removeElement(element).diagnostic) {
    return false;
  }
  // INVARIANT: Defer the collection of removed nodes, or each handle to a child of a detached
  // element searches all of that element.
  DetachedNodeCollectionDeferral collectionDeferral = documentState_->deferDetachedNodeCollection();
  xml::XMLDocument document = xmlDocument();
  (void)EnsureXMLSubtreeForSVGElement(document, element);
  return true;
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
  if (hasSourceStore()) {
    std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(element.handle_);
    if (IsInSource(element.handle_)) {
      if (std::optional<ParseDiagnostic> refusal =
              CheckAttributePayloadBudget(element, name, value)) {
        return RefusedEdit(*std::move(refusal));
      }
      components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
      xml::ApplySourceEditResult result = xmlDocument().setAttribute(*xmlNode, name, value);
      applyXMLMutations(result, /*sourceEdit=*/false, markSettledTransformPaint);
      return result;
    }
  }

  if (std::optional<ParseDiagnostic> refusal = CheckStylePayloadBudget(element, name, value)) {
    return RefusedEdit(*std::move(refusal));
  }
  xml::ApplySourceEditResult result;
  SVGElement mutableElement(element.handle_);
  result.diagnostic = setAttributeLikeParse(
      mutableElement, name, value, /*reportTypedDiagnostic=*/true, markSettledTransformPaint);
  return result;
}

xml::ApplySourceEditResult SVGDocument::removeElementAttribute(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name) {
  DocumentMutationBatch mutation(*documentState_, /*commitOnScopeExit=*/false);
  if (hasSourceStore()) {
    std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(element.handle_);
    if (IsInSource(element.handle_)) {
      components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
      xml::ApplySourceEditResult result = xmlDocument().removeAttribute(*xmlNode, name);
      applyXMLMutations(result);
      return result;
    }
  }

  SVGElement mutableElement(element.handle_);
  mutableElement.removeAttributeFromXMLMutation(name);
  xml::ApplySourceEditResult result;
  result.diagnostic = ApplyEditedTypedAttribute(mutableElement, name);
  return result;
}

xml::ApplySourceEditResult SVGDocument::insertElement(const SVGElement& parent,
                                                      const SVGElement& element,
                                                      std::optional<SVGElement> referenceElement) {
  // INVARIANT: Take write access first. The conversions to `EntityHandle` below stop the program
  // without it in ThreadingMode::ConcurrentDom.
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  if (!hasSourceStore()) {
    return result;
  }
  const std::optional<xml::XMLNode> parentNode = xml::XMLNode::TryCast(parent.handle_);
  if (!parentNode.has_value() || referenceElement == element) {
    return result;
  }

  std::optional<xml::XMLNode> referenceNode;
  if (referenceElement && referenceElement->belongsToRegistry(&documentState_->registry())) {
    referenceNode = xml::XMLNode::TryCast(referenceElement->handle_);
    if (!referenceNode.has_value()) {
      result.scope = xml::ReparseScope::ElementSubtree;
      result.diagnostic =
          ParseDiagnostic::Error("Cannot insert before an element without XML source identity",
                                 parentNode->getNodeLocation().value_or(FallbackRange()));
      return result;
    }
  }
  if (const char* error = InsertionError(parent, element, referenceElement)) {
    result.scope = xml::ReparseScope::ElementSubtree;
    result.diagnostic =
        ParseDiagnostic::Error(error, parentNode->getNodeLocation().value_or(FallbackRange()));
    return result;
  }

  xml::XMLDocument document = xmlDocument();
  const std::optional<SVGElement> oldParent = element.parentElement();
  {
    // INVARIANT: Defer the collection of removed nodes. The insertion reads the children of the
    // element after it detaches them, and each handle to one would search all of the element.
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    const xml::XMLNode insertedNode = EnsureXMLSubtreeForSVGElement(document, element);
    result = insertNodeIntoSource(*parentNode, insertedNode, referenceNode);
  }
  components::NodeLifetimeCollector::Collect(documentState_->registry());

  if (result.applied) {
    if (oldParent.has_value() && *oldParent != parent) {
      MarkChildRemoved(oldParent->entityHandle());
    }
    MarkChildInserted(parent.entityHandle(), element.entityHandle());
  }
  return result;
}

xml::ApplySourceEditResult SVGDocument::insertNodeIntoSource(
    const xml::XMLNode& parent, const xml::XMLNode& node,
    const std::optional<xml::XMLNode>& reference) {
  // INVARIANT: The source has no position for a reference that is not in it, so this inserts before
  // the next element that is, and then corrects the order in the tree.
  const std::optional<xml::XMLNode> sourceReference = FirstInSource(reference);

  // INVARIANT: An element that is only in the tree is written to the source as a new element.
  const EntityHandle parentHandle = parent.entityHandle();
  const EntityHandle handle = node.entityHandle();
  const auto& tree = handle.get<donner::components::TreeComponent>();
  const Entity oldNextSibling = tree.nextSibling();
  const Entity treeOnlyParent =
      IsInSource(parentHandle) && !IsInSource(handle) ? tree.parent() : Entity(entt::null);

  // INVARIANT: Detach an element that is only in the tree, or the insertion refuses it as a
  // partially source-backed node.
  if (treeOnlyParent != entt::null) {
    components::TreeMutation::Remove(handle);
  }
  xml::ApplySourceEditResult result;
  {
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
    // INVARIANT: An inserted element updates all styles, so its texts do not have to look for
    // stylesheets that depend on them. An inserted text does.
    std::optional<components::ScopedSkipTextContentStyles> skipStyles;
    if (node.type() == xml::XMLNode::Type::Element) {
      skipStyles.emplace(documentState_->registry());
    }
    result = InsertNodeWithSvgNames(xmlDocument(), parent, node, sourceReference);
    applyXMLMutations(result);
  }
  // INVARIANT: An applied insertion can have a diagnostic, such as for an invalid attribute.
  const bool inserted = result.applied || !result.diagnostic;
  if (!inserted && treeOnlyParent != entt::null) {
    components::TreeMutation::UndoRemove(EntityHandle(*handle.registry(), treeOnlyParent), handle,
                                         EntityHandle(*handle.registry(), oldNextSibling));
  } else if (inserted && reference != sourceReference) {
    components::TreeMutation::InsertBefore(parentHandle, handle, reference->entityHandle());
  }
  return result;
}

xml::ApplySourceEditResult SVGDocument::removeElement(const SVGElement& element) {
  // INVARIANT: Take write access first. The conversions to `EntityHandle` below stop the program
  // without it in ThreadingMode::ConcurrentDom.
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  // INVARIANT: Never remove the root `<svg>`. Layout, rendering and hit testing read its components
  // without a check.
  if (element == svgElement()) {
    xml::ApplySourceEditResult result;
    result.scope = xml::ReparseScope::ElementSubtree;
    const std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(element.handle_);
    result.diagnostic = ParseDiagnostic::Error(
        "Cannot remove the document root element",
        xmlNode.has_value() ? xmlNode->getNodeLocation().value_or(FallbackRange())
                            : FallbackRange());
    return result;
  }

  const std::optional<SVGElement> parent = element.parentElement();

  if (hasSourceStore()) {
    std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(element.handle_);
    if (IsInSource(element.handle_)) {
      components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
      xml::ApplySourceEditResult result = xmlDocument().removeNode(*xmlNode);
      applyXMLMutations(result);
      if (result.applied && parent.has_value()) {
        MarkChildRemoved(parent->entityHandle());
      }
      return result;
    }
  }

  if (parent.has_value()) {
    MarkChildRemoved(parent->entityHandle());
  }
  components::TreeMutation::Remove(element.handle_);
  return xml::ApplySourceEditResult();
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
    const EntityHandle handle = element.entityHandle();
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
  const Entity rootEntity = root.entityHandle().entity();
  for (const SVGElement& element : candidates) {
    if (IsAttachedWithoutSelectedAncestor(reg, element.entityHandle().entity(), rootEntity,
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
        parent.has_value() && seen.insert(parent->entityHandle().entity()).second) {
      parents.push_back(parent->entityHandle());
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
std::optional<ParseDiagnostic> ProjectTextAndStyleContents(EntityHandle handle,
                                                           const xml::XMLNode& node,
                                                           bool textChanged) {
  if (textChanged) {
    if (std::optional<ParseDiagnostic> diagnostic = ProjectTextContents(handle, node)) {
      return diagnostic;
    }
  }
  return ProjectStyleContents(handle, node);
}

}  // namespace

xml::ApplySourceEditResult SVGDocument::removeElements(std::span<const SVGElement> elements) {
  DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  result.scope = xml::ReparseScope::ElementSubtree;
  if (elements.empty()) {
    return result;
  }

  const std::vector<SVGElement> surviving =
      FilterTopLevelRemovableElements(access.registry(), svgElement(), elements);
  if (surviving.empty()) {
    return result;
  }

  const std::vector<EntityHandle> affectedParents = CollectUniqueParents(surviving);
  if (hasSourceStore()) {
    std::vector<xml::XMLNode> xmlNodes;
    std::vector<SVGElement> treeOnlyElements;
    for (const SVGElement& element : surviving) {
      if (IsInSource(element.handle_)) {
        xmlNodes.push_back(xml::XMLNode::TryCast(element.handle_).value());
      } else {
        treeOnlyElements.push_back(element);
      }
    }

    if (!xmlNodes.empty()) {
      components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
      result = xmlDocument().removeNodes(xmlNodes);
      applyXMLMutations(result);
    }
    for (const SVGElement& element : treeOnlyElements) {
      components::TreeMutation::Remove(element.handle_);
    }
    if (result.applied || !treeOnlyElements.empty()) {
      MarkAffectedParentsRemoved(affectedParents);
    }
    return result;
  }

  MarkAffectedParentsRemoved(affectedParents);
  for (const SVGElement& element : surviving) {
    components::TreeMutation::Remove(element.handle_);
  }
  return result;
}

xml::ApplySourceEditResult SVGDocument::revertElementInsertions(
    std::span<const SVGElement> elements, std::span<const xml::XMLSourceDelta> insertions) {
  [[maybe_unused]] DocumentWriteAccess access = writeAccess();
  xml::ApplySourceEditResult result;
  result.scope = xml::ReparseScope::ElementSubtree;
  if (elements.size() != insertions.size() || !hasSourceStore()) {
    result.diagnostic = ParseDiagnostic::Error(
        "Cannot revert element insertions without matching source edits", FallbackRange());
    return result;
  }

  std::vector<xml::XMLDocument::NodeInsertion> nodes;
  std::vector<SVGElement> parents;
  nodes.reserve(elements.size());
  parents.reserve(elements.size());
  for (std::size_t i = 0; i < elements.size(); ++i) {
    std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(elements[i].handle_);
    std::optional<SVGElement> parent = elements[i].parentElement();
    if (!node.has_value() || !parent.has_value()) {
      result.diagnostic = ParseDiagnostic::Error(
          "Cannot revert an element without XML source identity or a parent", FallbackRange());
      return result;
    }
    nodes.push_back(xml::XMLDocument::NodeInsertion{.node = *node, .insertion = insertions[i]});
    parents.push_back(*parent);
  }

  {
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
    result = xmlDocument().revertNodeInsertions(nodes);
    applyXMLMutations(result);
  }
  for (std::size_t i = 0; i < elements.size(); ++i) {
    if (!elements[i].parentElement().has_value()) {
      MarkChildRemoved(parents[i].entityHandle());
    }
  }
  return result;
}

xml::ApplySourceEditResult SVGDocument::setElementTextContent(const SVGElement& element,
                                                              std::string_view text) {
  // INVARIANT: Take write access first. The conversions to `EntityHandle` below stop the program
  // without it in ThreadingMode::ConcurrentDom.
  DocumentMutationBatch mutation(*documentState_);
  xml::ApplySourceEditResult result;
  result.scope = xml::ReparseScope::TextNode;
  if (!hasSourceStore()) {
    return result;
  }

  std::optional<xml::XMLNode> elementNode = xml::XMLNode::TryCast(element.handle_);
  if (!elementNode.has_value() || !IsInSource(element.handle_)) {
    result.diagnostic = ParseDiagnostic::Error(
        "Cannot set text content on an element without XML source identity", FallbackRange());
    return result;
  }

  const EntityHandle handle = elementNode->entityHandle();
  if (std::optional<RcString> refusal = details::WhyTextCannotBeStored(handle, text.size())) {
    result.diagnostic = ParseDiagnostic::Error(
        std::move(*refusal), elementNode->getNodeLocation().value_or(FallbackRange()));
    return result;
  }

  {
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
    components::ScopedSkipTextContentStyles skipStyles(documentState_->registry());
    result = xmlDocument().replaceElementContent(*elementNode, text);
    if (DropReplacedText(handle, result, text.empty())) {
      applyXMLMutations(result);
    }
    if (result.applied) {
      mutation.access().bumpMutationRevision();
    }
  }
  if (result.applied) {
    components::TreeMutation::InvalidateTextContentStyles(handle);
  }
  components::NodeLifetimeCollector::Collect(documentState_->registry());
  return result;
}

xml::ApplySourceEditResult SVGDocument::replaceElementTextSpans(
    const SVGElement& element, std::span<const xml::XMLTextSpanEdit> edits) {
  DocumentMutationBatch mutation(*documentState_);
  xml::ApplySourceEditResult result;
  result.scope = xml::ReparseScope::TextNode;
  if (!hasSourceStore() || edits.empty()) {
    return result;
  }

  std::optional<xml::XMLNode> elementNode = xml::XMLNode::TryCast(element.handle_);
  if (!elementNode.has_value()) {
    result.diagnostic = ParseDiagnostic::Error(
        "Cannot replace text spans on an element without XML source identity", FallbackRange());
    return result;
  }

  {
    DetachedNodeCollectionDeferral collectionDeferral =
        documentState_->deferDetachedNodeCollection();
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(documentState_->registry());
    std::optional<ContentsBeforeEdit> before;
    if (KeepLength(edits)) {
      before.emplace(source(), element);
    }
    result = xmlDocument().replaceElementTextSpans(*elementNode, edits);
    applyXMLMutations(result, /*sourceEdit=*/true);
    if (HasChangedContents(source(), element, result, before)) {
      mutation.access().bumpMutationRevision();
    }
  }
  components::NodeLifetimeCollector::Collect(documentState_->registry());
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

namespace {

bool HasProjectedAncestor(Registry& registry, Entity entity,
                          const std::unordered_set<Entity>& projectedRoots) {
  for (std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
       node; node = node->parentElement()) {
    if (projectedRoots.contains(node->entityHandle().entity())) {
      return true;
    }
  }
  return false;
}

/// Mark the document below \p root once, however many nodes \p mutations removed.
void MarkDocumentIfNodesWereRemoved(std::span<const xml::XMLMutation> mutations,
                                    EntityHandle root) {
  if (std::ranges::any_of(mutations, [](const xml::XMLMutation& mutation) {
        return mutation.kind == xml::XMLMutation::Kind::NodeRemoved;
      })) {
    MarkSubtreeReplaced(root);
  }
}

void ShiftUnprojectedStylesheetOffsets(Registry& registry,
                                       const std::unordered_set<Entity>& projectedRoots,
                                       const std::unordered_set<Entity>& reprojectedStylesheets,
                                       std::span<const xml::XMLSourceDelta> sourceDeltas) {
  if (sourceDeltas.empty()) {
    return;
  }
  for (auto view = registry.view<components::StylesheetComponent>(); auto entity : view) {
    if (reprojectedStylesheets.contains(entity) || projectedRoots.contains(entity)) {
      continue;
    }
    auto& sheet = view.get<components::StylesheetComponent>(entity);
    if (sheet.isUserAgentStylesheet || sheet.sourceMap.empty() ||
        HasProjectedAncestor(registry, entity, projectedRoots)) {
      continue;
    }
    for (const xml::XMLSourceDelta& delta : sourceDeltas) {
      sheet.sourceMap.shiftSourceOffsets(delta.offset, delta.removedLength, delta.insertedLength);
    }
  }
}

}  // namespace

xml::XMLDocument SVGDocument::xmlDocument() const {
  return xml::internal::EnsureXMLDocumentFromRegistry(documentState_->sharedRegistry());
}

void SVGDocument::applyXMLMutations(xml::ApplySourceEditResult& result, bool sourceEdit,
                                    bool markSettledTransformPaint) {
  const std::span<const xml::XMLSourceDelta> deltas =
      sourceEdit ? std::span<const xml::XMLSourceDelta>(result.sourceDeltas)
                 : std::span<const xml::XMLSourceDelta>();
  std::unordered_set<Entity> projectedRoots;
  std::unordered_set<Entity> reprojectedStylesheets;
  for (const xml::XMLMutation& mutation : result.mutations) {
    // INVARIANT: Skip a changed value inside a subtree that was replaced. Projecting the subtree
    // already read the final text.
    if (HasProjectedAncestor(documentState_->registry(), mutation.node.entityHandle().entity(),
                             projectedRoots) &&
        mutation.kind == xml::XMLMutation::Kind::NodeValueChanged) {
      continue;
    }
    std::optional<ParseDiagnostic> projectionDiagnostic =
        applyXMLMutation(mutation, deltas, markSettledTransformPaint);
    if (projectionDiagnostic.has_value() && !result.diagnostic.has_value()) {
      result.diagnostic = std::move(projectionDiagnostic);
    } else if (!projectionDiagnostic.has_value() &&
               mutation.kind == xml::XMLMutation::Kind::NodeValueChanged) {
      if (const std::optional<xml::XMLNode> element = NodeValueMutationElement(mutation)) {
        reprojectedStylesheets.insert(element->entityHandle().entity());
      }
    }
    if (mutation.kind == xml::XMLMutation::Kind::SubtreeReplaced) {
      projectedRoots.insert(mutation.node.entityHandle().entity());
    }
  }
  MarkDocumentIfNodesWereRemoved(result.mutations, rootEntityHandle());
  ShiftUnprojectedStylesheetOffsets(documentState_->registry(), projectedRoots,
                                    reprojectedStylesheets, result.sourceDeltas);
}

namespace {

bool HasValidElementOrDocumentTarget(EntityHandle handle, const xml::XMLMutation& mutation) {
  if (!handle) {
    return false;
  }
  if (handle.all_of<components::ElementTypeComponent>()) {
    return true;
  }
  return mutation.kind == xml::XMLMutation::Kind::SubtreeReplaced &&
         mutation.node.type() == xml::XMLNode::Type::Document;
}

}  // namespace

std::optional<ParseDiagnostic> SVGDocument::applyXMLMutation(
    const xml::XMLMutation& mutation, std::span<const xml::XMLSourceDelta> deltas,
    bool markSettledTransformPaint) {
  if (mutation.kind == xml::XMLMutation::Kind::SourceDiagnosticChanged) {
    // INVARIANT: Do not return this diagnostic. The result already has the failure of this edit,
    // and this one can be about an earlier edit, so a good edit would be reported as failed.
    return std::nullopt;
  }

  if (mutation.kind == xml::XMLMutation::Kind::NodeValueChanged) {
    return applyNodeValueXMLMutation(mutation, deltas);
  }

  if (mutation.kind == xml::XMLMutation::Kind::NodeRemoved) {
    RemoveLinkedStylesheet(mutation.node.entityHandle(), rootEntityHandle());
    // INVARIANT: Leave the document mark to applyXMLMutations(). Marking it here would visit the
    // whole document again for each removed node.
    return std::nullopt;
  }

  if (mutation.kind == xml::XMLMutation::Kind::NodeInserted) {
    // INVARIANT: Mark the subtree even if there is an error. Everything except the rejected
    // attribute or text has changed.
    std::optional<ParseDiagnostic> diagnostic =
        projectXMLSubtree(mutation.node, /*contentsReparsed=*/true);
    MarkSubtreeReplaced(mutation.node.entityHandle());
    return diagnostic;
  }

  const EntityHandle handle = mutation.node.entityHandle();
  if (!HasValidElementOrDocumentTarget(handle, mutation)) {
    return ParseDiagnostic::Error("XML mutation target is not an SVG element",
                                  MutationRange(source(), mutation));
  }

  if (IsAttributeMutation(mutation.kind)) {
    return applyAttributeXMLMutation(mutation, handle, markSettledTransformPaint);
  }
  if (mutation.kind == xml::XMLMutation::Kind::SubtreeReplaced) {
    std::optional<ParseDiagnostic> diagnostic =
        projectXMLSubtree(mutation.node, /*contentsReparsed=*/true);
    MarkSubtreeReplaced(handle);
    return diagnostic;
  }

  UTILS_UNREACHABLE();
}

std::optional<ParseDiagnostic> SVGDocument::applyNodeValueXMLMutation(
    const xml::XMLMutation& mutation, std::span<const xml::XMLSourceDelta> deltas) {
  if (mutation.node.type() == xml::XMLNode::Type::ProcessingInstruction) {
    SyncPrologXmlStylesheet(mutation.node, rootEntityHandle());
    return std::nullopt;
  }
  const std::optional<xml::XMLNode> element = NodeValueMutationElement(mutation);
  std::optional<ParseDiagnostic> diagnostic;
  if (mutation.value.has_value() && element.has_value() && CanReparseDescriptiveText(*element)) {
    diagnostic = reparseDescriptiveText(*element);
  } else {
    diagnostic = ApplyNodeValueChanged(source(), mutation, deltas);
  }
  if (element) {
    if (diagnostic) {
      components::RejectSelectorContentProjection(element->entityHandle());
    } else {
      components::AcceptSelectorTextValueProjection(element->entityHandle());
      components::TreeMutation::InvalidateTextContentStyles(element->entityHandle());
    }
  }
  return diagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::reparseDescriptiveText(const xml::XMLNode& node) {
  if (!CanReparseDescriptiveText(node)) {
    return std::nullopt;
  }
  return documentState_->registry()
      .ctx()
      .get<components::SVGDocumentContext>()
      .parseEditedElementContents(source(), SVGElement(node.entityHandle()), node);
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

std::optional<ParseDiagnostic> SVGDocument::applyAttributeXMLMutation(
    const xml::XMLMutation& mutation, EntityHandle handle, bool markSettledTransformPaint) {
  DocumentMutationBatch batch(*documentState_, /*commitOnScopeExit=*/false);
  if (IsNamespaceDeclaration(mutation.attributeName)) {
    UpdateNamespaceMembership(mutation.node);
    MarkSubtreeReplaced(handle);
    std::optional<ParseDiagnostic> diagnostic =
        projectXMLSubtree(mutation.node, /*contentsReparsed=*/false);
    if (mutation.attributeName.namespacePrefix == "xmlns") {
      ReconcileSubtreeNamespaceHrefs(mutation.node, mutation.attributeName.name);
    }
    return diagnostic;
  }
  SVGElement element(handle);
  if (mutation.kind == xml::XMLMutation::Kind::AttributeSet) {
    if (!mutation.value.has_value()) {
      return ParseDiagnostic::Error("XML AttributeSet mutation is missing a value",
                                    MutationRange(source(), mutation));
    }
    if (std::optional<ParseDiagnostic> diagnostic = ReserveProjectedAttributesForAttributeSet(
            element, mutation.node, mutation.attributeName, *mutation.value)) {
      diagnostic->range = MutationRange(source(), mutation);
      return diagnostic;
    }
    std::optional<ParseDiagnostic> diagnostic =
        setAttributeLikeParse(element, mutation.attributeName, *mutation.value,
                              /*reportTypedDiagnostic=*/true, markSettledTransformPaint);
    if (diagnostic.has_value()) {
      diagnostic->range = MutationRange(source(), mutation);
    }
    return diagnostic;
  }

  // INVARIANT: A removal only frees memory, so it is never refused. If the other attributes are
  // still over the limit, the element keeps the charge that it had.
  (void)ReserveProjectedAttributes(handle, mutation.node);
  element.removeAttributeFromXMLMutation(mutation.attributeName);
  std::optional<ParseDiagnostic> diagnostic =
      ApplyEditedTypedAttribute(element, mutation.attributeName);
  if (diagnostic.has_value()) {
    diagnostic->range = MutationRange(source(), mutation);
  }
  return diagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLAttributes(const xml::XMLNode& node,
                                                                 bool builtTypedElement) {
  const EntityHandle handle = node.entityHandle();
  SVGElement element(handle);
  // INVARIANT: Call the parser for a new element. Only it applies some things, such as the `href`
  // of an image or the text of a `<title>`.
  const auto& parseBuiltElement =
      handle.registry()->ctx().get<components::SVGDocumentContext>().parseBuiltElement;
  std::optional<ParseDiagnostic> firstDiagnostic;
  if (builtTypedElement && parseBuiltElement) {
    firstDiagnostic = parseBuiltElement(source(), element, node);
  }

  for (const xml::XMLQualifiedNameRef& attributeName : node.attributes()) {
    std::optional<RcString> value = node.getAttribute(attributeName);
    if (!value.has_value()) {
      continue;
    }

    if (std::optional<ParseDiagnostic> diagnostic =
            setAttributeLikeParse(element, attributeName, *value,
                                  /*reportTypedDiagnostic=*/false)) {
      diagnostic->range = AttributeRange(source(), node, attributeName);
      if (!firstDiagnostic) {
        firstDiagnostic = std::move(diagnostic);
      }
    }
  }
  return firstDiagnostic;
}

void SVGDocument::applyDirectXMLChange(const std::function<void()>& change,
                                       const xml::XMLMutation& mutation) {
  // INVARIANT: Hold write access until the elements are built, or another thread can see them
  // without a type.
  [[maybe_unused]] DocumentWriteAccess access = documentState_->write();
  change();
  if (mutation.kind == xml::XMLMutation::Kind::NodeInserted) {
    buildInsertedXMLElements(mutation.node.entityHandle());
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
      (void)parseBuiltElement(source(), element, node);
    }
  }
  if (!attributesFit || ProjectTextContents(handle, node) || ParseNewStyleContents(handle, node)) {
    components::RejectSelectorContentProjection(handle);
  } else {
    components::CompleteSelectorContentProjection(handle, /*contentsReparsed=*/true);
  }
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLSubtree(const xml::XMLNode& node,
                                                              bool contentsReparsed) {
  if (node.type() == xml::XMLNode::Type::ProcessingInstruction) {
    SyncPrologXmlStylesheet(node, rootEntityHandle());
    return std::nullopt;
  }
  if (node.type() == xml::XMLNode::Type::Document) {
    SyncDocumentPrologXmlStylesheets(node, rootEntityHandle());
    const auto rootXml = xml::XMLNode::TryCast(rootEntityHandle());
    return rootXml ? projectXMLSubtree(*rootXml, contentsReparsed) : std::nullopt;
  }
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }
  return projectXMLElementSubtree(node, contentsReparsed);
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLElementSubtree(const xml::XMLNode& node,
                                                                     bool contentsReparsed) {
  const EntityHandle handle = node.entityHandle();
  const ProjectedElement projected = EnsureProjectedElementComponents(handle, node);

  std::optional<ParseDiagnostic> attributeDiagnostic;
  std::optional<ParseDiagnostic> contentDiagnostic = ReserveProjectedAttributes(handle, node);
  if (!contentDiagnostic) {
    attributeDiagnostic = projectXMLAttributes(node, projected.builtTypedElement);
    contentDiagnostic = projectXMLElementText(node, projected.builtTypedElement, contentsReparsed);
  }
  if (contentDiagnostic) {
    if (contentsReparsed) {
      components::RejectSelectorContentProjection(handle);
    }
    return attributeDiagnostic ? attributeDiagnostic : contentDiagnostic;
  }

  components::CompleteSelectorContentProjection(handle, contentsReparsed);
  std::optional<ParseDiagnostic> firstDiagnostic = std::move(attributeDiagnostic);
  // INVARIANT: Do not stop at an invalid attribute or at an error in a child. The XML tree already
  // has all children, and the SVG tree would lack those that are skipped.
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    std::optional<ParseDiagnostic> diagnostic = projectXMLSubtree(*child, contentsReparsed);
    if (!firstDiagnostic) {
      firstDiagnostic = std::move(diagnostic);
    }
  }
  return firstDiagnostic;
}

std::optional<ParseDiagnostic> SVGDocument::projectXMLElementText(const xml::XMLNode& node,
                                                                  bool builtTypedElement,
                                                                  bool contentsReparsed) {
  // INVARIANT: Parse descriptive text again only if the contents were reparsed. An existing element
  // that is projected again for another reason, such as an `xmlns` edit on an ancestor, keeps its
  // text.
  if (!builtTypedElement && contentsReparsed) {
    if (std::optional<ParseDiagnostic> diagnostic = reparseDescriptiveText(node)) {
      return diagnostic;
    }
  }
  return ProjectTextAndStyleContents(node.entityHandle(), node,
                                     builtTypedElement || contentsReparsed);
}

}  // namespace donner::svg
