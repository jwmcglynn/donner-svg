#include "donner/svg/ElementClone.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/UseReference.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ClassComponent.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/HyperlinkComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/PathLengthComponent.h"
#include "donner/svg/components/PreserveAspectRatioComponent.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/TreeMutation.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimateTransformComponent.h"
#include "donner/svg/components/animation/AnimateValueComponent.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/animation/SetAnimationComponent.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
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
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shape/CircleComponent.h"
#include "donner/svg/components/shape/EllipseComponent.h"
#include "donner/svg/components/shape/LineComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/components/shape/PolyComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/components/style/SelectorContent.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/components/text/TextPositioningComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/renderer/AnimationPresentation.h"

namespace donner::svg::details {

namespace {

/// Components that hold what the author wrote. Attributes and stylesheets are copied separately.
using AuthoredComponents = entt::type_list<
    components::AnimateMotionComponent, components::AnimateTransformComponent,
    components::AnimateValueComponent, components::AnimationTimingComponent,
    components::CircleComponent, components::ClassComponent, components::ClipPathComponent,
    components::ConditionalProcessingComponent, components::DescriptiveTextComponent,
    components::ElementTypeComponent, components::EllipseComponent, components::FEBlendComponent,
    components::FEColorMatrixComponent, components::FEComponentTransferComponent,
    components::FECompositeComponent, components::FEConvolveMatrixComponent,
    components::FEDiffuseLightingComponent, components::FEDisplacementMapComponent,
    components::FEDropShadowComponent, components::FEFloodComponent, components::FEFuncComponent,
    components::FEGaussianBlurComponent, components::FEImageComponent, components::FEMergeComponent,
    components::FEMergeNodeComponent, components::FEMorphologyComponent,
    components::FEOffsetComponent, components::FESpecularLightingComponent,
    components::FETileComponent, components::FETurbulenceComponent, components::FilterComponent,
    components::FilterPrimitiveComponent, components::GradientComponent,
    components::HyperlinkComponent, components::IdComponent, components::ImageComponent,
    components::LightSourceComponent, components::LineComponent,
    components::LinearGradientComponent, components::MPathComponent, components::MarkerComponent,
    components::MaskComponent, components::NoAttributeRoomComponent, components::PathComponent,
    components::PathLengthComponent, components::PatternComponent, components::PolyComponent,
    components::PreserveAspectRatioComponent, components::RadialGradientComponent,
    components::RectComponent, components::RenderingBehaviorComponent,
    components::SetAnimationComponent, components::SizedElementComponent, components::StopComponent,
    components::StyleComponent, components::SymbolComponent, components::TextChunkPositionComponent,
    components::TextComponent, components::TextPathComponent, components::TextPositioningComponent,
    components::TextRootComponent, components::TransformComponent, components::ViewBoxComponent>;

template <typename Component>
void CopyComponent(EntityHandle source, EntityHandle target) {
  if (!source.all_of<Component>()) {
    target.remove<Component>();
  } else if constexpr (std::is_empty_v<Component>) {
    target.emplace_or_replace<Component>();
  } else {
    Component copy = source.get<Component>();
    target.emplace_or_replace<Component>(std::move(copy));
  }
}

using CopyFunction = void (*)(EntityHandle source, EntityHandle target);

template <typename... Components>
constexpr std::array<CopyFunction, sizeof...(Components)> CopyFunctions(
    entt::type_list<Components...>) {
  return {&CopyComponent<Components>...};
}

void CopyAttributes(EntityHandle source, EntityHandle target) {
  const auto* attributes = source.try_get<donner::components::AttributesComponent>();
  if (attributes == nullptr) {
    return;
  }
  auto& targetAttributes = target.get_or_emplace<donner::components::AttributesComponent>();
  for (const xml::XMLQualifiedNameRef& name : attributes->attributes()) {
    targetAttributes.setAttribute(*target.registry(), name, attributes->getAttribute(name).value());
  }
}

/// The text of the `<style>` element \p source. The parser leaves text that is not CSS only in the
/// tree, not in \p stylesheet.
RcString StyleText(EntityHandle source, const components::StylesheetComponent& stylesheet) {
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(source);
  if (stylesheet.isCssType() || !node) {
    return stylesheet.text;
  }
  std::string text;
  for (std::optional<xml::XMLNode> child = node->firstChild(); child;
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      const RcString value = child->value().value_or(RcString());
      text.append(value.data(), value.size());
    }
  }
  return RcString(text);
}

/// Parse the contents again, since the source map of the original does not apply to the copy.
/// Returns false when the document's payload budget refused the stylesheet or non-CSS style text.
bool CopyStylesheet(EntityHandle source, EntityHandle target, bool copyText) {
  std::optional<SVGStyleElement> style = ElementFactory::TryWrapStyle(target);
  const auto* stylesheet = source.try_get<components::StylesheetComponent>();
  if (!style.has_value() || stylesheet == nullptr) {
    return copyText;
  }
  const RcString type = stylesheet->type;
  const RcString media = stylesheet->media;
  const bool disabled = stylesheet->disabled;
  // INVARIANT: The type is set before the contents, since it selects how they are charged.
  components::GetOrCreateStylesheet(target).type = type;
  const RcString textToCopy = copyText ? StyleText(source, *stylesheet) : RcString();
  style->setContents(textToCopy);
  auto& targetStylesheet = components::GetOrCreateStylesheet(target);
  const bool accepted = textToCopy.empty() || targetStylesheet.text == textToCopy;
  targetStylesheet.type = type;
  targetStylesheet.disabled = disabled;
  if (!accepted) {
    components::ResetSelectorTextContent(target);
    targetStylesheet = targetStylesheet.withoutContents();
    targetStylesheet.type = type;
    targetStylesheet.disabled = disabled;
    if (auto* budget = target.registry()->ctx().find<components::ParsedPayloadResourceBudget>()) {
      (void)budget->reserve(target.entity(), 0,
                            components::ParsedPayloadResourceBudget::Category::Stylesheet);
    }
  } else if (!targetStylesheet.isCssType()) {
    const RcString retainedText = targetStylesheet.text;
    targetStylesheet = targetStylesheet.withoutContents();
    targetStylesheet.type = type;
    targetStylesheet.text = retainedText;
    targetStylesheet.disabled = disabled;
  }
  std::ignore = targetStylesheet.setMedia(media);
  return copyText && accepted;
}

void ClearText(EntityHandle handle) {
  if (auto* text = handle.try_get<components::TextComponent>()) {
    text->text = RcString();
    text->textChunks.clear();
  }
  handle.remove<components::DescriptiveTextComponent>();
  if (auto* budget = handle.registry()->ctx().find<components::ParsedPayloadResourceBudget>()) {
    (void)budget->reserve(handle.entity(), 0,
                          components::ParsedPayloadResourceBudget::Category::ProjectedText);
  }
}

/// Reserve the bytes for the child elements of the text of \p handle. \ref CopyTextNodes adds the
/// text nodes, and each one counts when it is inserted. Text without room reserves nothing.
void ReserveChildElementsOfText(EntityHandle handle) {
  auto* budget = handle.registry()->ctx().find<components::ParsedPayloadResourceBudget>();
  if (budget == nullptr || !handle.all_of<components::TextComponent>() ||
      budget->refusedContents().contains(handle.entity())) {
    return;
  }
  std::size_t count = 0;
  components::ForAllChildrenSplittingText(handle, [&count](EntityHandle) { ++count; });
  if (const std::optional<std::size_t> bytes =
          components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(0, count)) {
    (void)budget->reserve(handle.entity(), *bytes,
                          components::ParsedPayloadResourceBudget::Category::ProjectedText);
  }
}

/// Whether `cloneNode` copies \p child. It leaves out XML elements that have no SVG element.
bool IsCopiedElement(EntityHandle child) {
  return child.all_of<components::ElementTypeComponent>() &&
         !child.all_of<components::ShadowTreeRootComponent>();
}

void CloneDirectTextChild(xml::XMLDocument& document, EntityHandle clone, EntityHandle child,
                          EntityHandle nextCloneElement) {
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(child);
  if (!node.has_value() ||
      (node->type() != xml::XMLNode::Type::Data && node->type() != xml::XMLNode::Type::CData)) {
    return;
  }
  const RcString value = node->value().value_or(RcString());
  if (value.empty()) {
    return;
  }
  const xml::XMLNode copy = node->type() == xml::XMLNode::Type::CData
                                ? xml::XMLNode::CreateCDataNode(document, value)
                                : xml::XMLNode::CreateDataNode(document, value);
  components::TreeMutation::InsertBefore(clone, copy.entityHandle(), nextCloneElement);
}

}  // namespace

bool CopyElementState(EntityHandle source, EntityHandle target, bool copyText) {
  // INVARIANT: A running animation can keep its value in place of the authored one. Without the
  // restore, the copy would get the animated value.
  components::RestoreAnimationPresentationForMutation(*source.registry(), source.entity());

  // INVARIANT: The functions are called through a table. The linker inlines small functions that
  // have only one direct call, and this function would become too large for the browser package.
  static constexpr auto kCopyFunctions = CopyFunctions(AuthoredComponents{});
  for (const CopyFunction copy : kCopyFunctions) {
    copy(source, target);
  }
  CopyAttributes(source, target);
  if (target.get<components::ElementTypeComponent>().type() == ElementType::Use) {
    RetargetUseFromAttributes(target);
  }
  if (auto* budget = target.registry()->ctx().find<components::ParsedPayloadResourceBudget>();
      budget != nullptr && copyText) {
    budget->copyRefusedContents(source.entity(), target.entity());
  }
  const bool stylesheetAccepted = CopyStylesheet(source, target, copyText);

  if (!copyText) {
    ClearText(target);
    return false;
  }
  ReserveChildElementsOfText(target);
  return target.get<components::ElementTypeComponent>().type() != ElementType::Style ||
         stylesheetAccepted;
}

void CopyTextNodes(xml::XMLDocument document,
                   std::span<const std::pair<EntityHandle, EntityHandle>> clones) {
  for (const auto& [source, clone] : clones) {
    if (clone.get<components::ElementTypeComponent>().type() == ElementType::Style) {
      components::ResetSelectorTextContent(clone);
    }
    std::vector<EntityHandle> cloneChildren;
    donner::components::ForAllChildren(
        clone, [&cloneChildren](EntityHandle child) { cloneChildren.push_back(child); });

    std::size_t nextElementIndex = 0;
    donner::components::ForAllChildren(source, [&](EntityHandle child) {
      if (IsCopiedElement(child)) {
        if (nextElementIndex < cloneChildren.size()) {
          ++nextElementIndex;
        }
        return;
      }
      const EntityHandle next = nextElementIndex < cloneChildren.size()
                                    ? cloneChildren[nextElementIndex]
                                    : EntityHandle();
      CloneDirectTextChild(document, clone, child, next);
    });
  }
}

}  // namespace donner::svg::details
