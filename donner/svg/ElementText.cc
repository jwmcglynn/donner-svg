#include "donner/svg/ElementText.h"

#include <utility>
#include <vector>

#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/svg/ElementFactory.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/TreeMutation.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/SelectorContent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg::details {

namespace {

using donner::components::TreeComponent;
using Budget = components::ParsedPayloadResourceBudget;

/// How an element stores its direct text.
enum class TextStorage {
  None,         //!< Not stored.
  Direct,       //!< In a \ref components::TextComponent, split at the child elements.
  Descriptive,  //!< As one string, for `<title>`, `<desc>` and `<metadata>`.
  Stylesheet,   //!< As CSS.
  TreeOnly,     //!< Only in the XML tree, for `<script>`.
};

TextStorage StorageOf(EntityHandle element) {
  if (element.all_of<components::TextComponent>()) {
    return TextStorage::Direct;
  }
  const auto* type = element.try_get<components::ElementTypeComponent>();
  switch (type != nullptr ? type->type() : ElementType::Unknown) {
    case ElementType::Title:
    case ElementType::Desc:
    case ElementType::Metadata: return TextStorage::Descriptive;
    case ElementType::Style: return TextStorage::Stylesheet;
    case ElementType::Script: return TextStorage::TreeOnly;
    default: return TextStorage::None;
  }
}

bool IsTextXmlNode(EntityHandle child) {
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(child);
  return node.has_value() &&
         (node->type() == xml::XMLNode::Type::Data || node->type() == xml::XMLNode::Type::CData);
}

void ReplaceXmlTextChildren(EntityHandle element, const RcString& text) {
  if (text.empty()) {
    return;
  }
  xml::XMLDocument xmlDoc = xml::internal::EnsureXMLDocumentFromRegistry(
      element.registry()->ctx().get<components::SVGDocumentContext>().sharedRegistry());
  xml::XMLNode data = xml::XMLNode::CreateDataNode(xmlDoc, text);
  components::TreeMutation::AppendChild(element, data.entityHandle());
}

/// Reserve the bytes for the text of \p element, which becomes one node of \p size bytes.
void ReserveTextNode(EntityHandle element, std::size_t size) {
  if (auto* budget = element.registry()->ctx().find<Budget>()) {
    const std::optional<std::size_t> bytes =
        size == 0 ? std::optional<std::size_t>(0) : Budget::estimateProjectedContentBytes(size, 1);
    (void)budget->reserve(element.entity(), bytes.value_or(0), Budget::Category::ProjectedText);
  }
}

void ApplyElementContents(EntityHandle element, const RcString& text) {
  switch (StorageOf(element)) {
    case TextStorage::Direct: {
      auto& component = element.get<components::TextComponent>();
      component.text = text;
      component.textChunks.clear();
      component.textChunks.emplace_back(text);
      ReserveTextNode(element, text.size());
      (void)components::InvalidateTextLayout(element);
      break;
    }
    case TextStorage::Descriptive:
      element.get_or_emplace<components::DescriptiveTextComponent>().text = text;
      ReserveTextNode(element, text.size());
      break;
    case TextStorage::Stylesheet: {
      auto& stylesheetComponent = components::GetOrCreateStylesheet(element);
      if (!stylesheetComponent.isCssType()) {
        stylesheetComponent = stylesheetComponent.withoutContents();
        stylesheetComponent.text = text;
        if (auto* budget = element.registry()->ctx().find<Budget>()) {
          const std::optional<std::size_t> retainedBytes =
              text.empty() ? std::optional<std::size_t>(0)
                           : Budget::estimateProjectedContentBytes(text.size(), 1);
          if (retainedBytes.has_value()) {
            (void)budget->reserve(element.entity(), *retainedBytes, Budget::Category::Stylesheet);
          } else {
            budget->recordRejection();
          }
        }
        components::RenderingContext(*element.registry()).invalidateRenderTree();
      } else {
        ElementFactory::TryWrapStyle(element)->setContents(text);
      }
      break;
    }
    case TextStorage::TreeOnly:
    case TextStorage::None: break;
  }
}

}  // namespace

std::optional<RcString> WhyTextCannotBeStored(EntityHandle element, std::size_t bytes) {
  if (bytes == 0) {
    return std::nullopt;
  }
  const TextStorage storage = StorageOf(element);
  if (storage == TextStorage::None) {
    return RcString("Text is not supported directly in this element");
  }

  std::optional<std::size_t> retainedBytes = Budget::estimateProjectedContentBytes(bytes, 1);
  Budget::Category category = Budget::Category::ProjectedText;
  if (storage == TextStorage::Stylesheet && retainedBytes.has_value()) {
    retainedBytes = Budget::estimateStylesheetPreflightBytes(bytes, *retainedBytes);
    category = Budget::Category::Stylesheet;
  }
  const auto* budget = element.registry()->ctx().find<Budget>();
  if (!retainedBytes.has_value() ||
      (budget != nullptr && !budget->canReserve(element.entity(), *retainedBytes, category))) {
    return RcString("The text exceeds the memory limit of the document");
  }
  return std::nullopt;
}

void ReplaceContentWithText(EntityHandle element, const RcString& text) {
  Registry& registry = *element.registry();
  const bool wasEmpty = components::IsSelectorEmpty(registry, element.entity(), nullptr);
  {
    components::ScopedSuppressProjectedContentRefresh suppressRefresh(registry);
    components::ScopedSkipTextContentStyles skipStyles(registry);
    for (Entity child = element.get<TreeComponent>().firstChild(); child != entt::null;) {
      const Entity next = registry.get<TreeComponent>(child).nextSibling();
      if (!registry.all_of<components::ShadowEntityComponent>(child)) {
        components::TreeMutation::RemoveChild(element, EntityHandle(registry, child));
      }
      child = next;
    }

    components::ResetSelectorTextContent(element);
    ApplyElementContents(element, text);
    if (!text.empty() && StorageOf(element) != TextStorage::None) {
      // INVARIANT: For a stylesheet, ApplyElementContents can already have replaced the text nodes.
      // There must be only one afterwards.
      bool hasDataChild = false;
      for (Entity child = element.get<TreeComponent>().firstChild(); child != entt::null;
           child = registry.get<TreeComponent>(child).nextSibling()) {
        if (IsTextXmlNode(EntityHandle(registry, child))) {
          hasDataChild = true;
          break;
        }
      }
      if (!hasDataChild) {
        ReplaceXmlTextChildren(element, text);
      }
    }
  }
  if (wasEmpty != components::IsSelectorEmpty(registry, element.entity(), nullptr)) {
    components::TreeMutation::InvalidateTextContentStyles(element);
  }
}

Expected<void, DomError> ExecuteChangesAndAppendText(
    EntityHandle element, std::vector<donner::components::TreeChange> changes,
    const RcString& text) {
  Registry& registry = *element.registry();
  if (text.empty()) {
    return donner::components::ExecuteTreeChanges(registry, changes);
  }
  xml::XMLDocument xmlDoc = xml::internal::EnsureXMLDocumentFromRegistry(
      registry.ctx().get<components::SVGDocumentContext>().sharedRegistry());
  const EntityHandle node = xml::XMLNode::CreateDataNode(xmlDoc, text).entityHandle();
  changes.push_back(donner::components::TreeChange::InsertNode(element, node));
  Expected<void, DomError> result = donner::components::ExecuteTreeChanges(registry, changes);
  if (!result) {
    registry.destroy(node.entity());
  }
  return result;
}

}  // namespace donner::svg::details
