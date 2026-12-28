#include "donner/svg/SVGWriter.h"

#include <optional>
#include <string>
#include <utility>

#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"

namespace donner::svg {
namespace {

bool IsShadowEntity(const Registry& registry, Entity entity) {
  return registry.all_of<components::ShadowEntityComponent>(entity) ||
         registry.all_of<components::ShadowTreeRootComponent>(entity);
}

bool IsSvgElementEntity(const Registry& registry, Entity entity) {
  return registry.all_of<components::ElementTypeComponent>(entity);
}

std::optional<bool> IsInSvgNamespace(const Registry& registry, Entity entity) {
  const auto* type = registry.try_get<components::ElementTypeComponent>(entity);
  return type != nullptr ? std::make_optional(type->inSvgNamespace()) : std::nullopt;
}

/// Like \ref IsInSvgNamespace, for a tree whose root element does not declare the SVG namespace, so
/// that an element that is outside of it in the tree can belong to it in the written text.
std::optional<bool> IsKnownInSvgNamespace(const Registry& registry, Entity entity) {
  return IsInSvgNamespace(registry, entity) == true ? std::make_optional(true) : std::nullopt;
}

/// Whether the name of \p root means the SVG namespace by the declarations in the tree.
bool DeclaresSvgNamespace(const Registry& registry, Entity root) {
  const auto* namespaces = registry.ctx().find<xml::components::XMLNamespaceContext>();
  const auto* tree = registry.try_get<donner::components::TreeComponent>(root);
  return namespaces != nullptr && tree != nullptr &&
         namespaces->getNamespaceUri(registry, root, tree->tagName().namespacePrefix) ==
             xml::components::kSvgNamespaceUri;
}

bool IsAttachedPrologXmlStylesheet(const Registry& registry, Entity entity) {
  const auto* nodeType = registry.try_get<xml::components::XMLNodeTypeComponent>(entity);
  if (nodeType == nullptr || nodeType->type() != xml::XMLNodeType::ProcessingInstruction) {
    return false;
  }
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  const auto* sheet = registry.try_get<components::StylesheetComponent>(entity);
  return tree != nullptr && tree->tagName().name == "xml-stylesheet" && sheet != nullptr &&
         sheet->isDocumentLinkedStylesheet;
}

std::optional<xml::WriteError> AppendPrologXmlStylesheets(
    const EntityHandle rootHandle, const xml::internal::XmlEntityWriteOptions& options,
    std::string& out) {
  const Registry& registry = *rootHandle.registry();
  const auto* rootTree = registry.try_get<donner::components::TreeComponent>(rootHandle.entity());
  if (rootTree == nullptr || rootTree->parent() == entt::null) {
    return std::nullopt;
  }
  const auto* parentTree = registry.try_get<donner::components::TreeComponent>(rootTree->parent());
  if (parentTree == nullptr) {
    return std::nullopt;
  }

  for (Entity child = parentTree->firstChild(); child != entt::null && child != rootHandle.entity();
       child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
    if (!IsAttachedPrologXmlStylesheet(registry, child)) {
      continue;
    }
    Expected<std::string, xml::WriteError> pi =
        xml::internal::WriteXmlEntity(EntityHandle(*rootHandle.registry(), child), options);
    if (!pi.has_value()) {
      return std::move(pi.error());
    }
    out.append(pi.value());
  }
  return std::nullopt;
}

/// Options for a tree of SVG elements, which leave generated shadow content out.
xml::internal::XmlEntityWriteOptions SvgWriteOptions() {
  xml::internal::XmlEntityWriteOptions options;
  options.skipEntity = &IsShadowEntity;
  options.isElementEntity = &IsSvgElementEntity;
  return options;
}

}  // namespace

Expected<std::string, xml::WriteError> WriteSvg(const SVGDocument& document) {
  DocumentReadAccess access = document.readAccess();
  xml::internal::XmlEntityWriteOptions options = SvgWriteOptions();
  options.rootNamespaceUri = xml::components::kSvgNamespaceUri;

  const EntityHandle rootHandle = document.rootEntityHandle();
  options.isInRootNamespace = DeclaresSvgNamespace(*rootHandle.registry(), rootHandle.entity())
                                  ? &IsInSvgNamespace
                                  : &IsKnownInSvgNamespace;
  std::string out;
  if (std::optional<xml::WriteError> err = AppendPrologXmlStylesheets(rootHandle, options, out)) {
    return Unexpected(std::move(*err));
  }
  Expected<std::string, xml::WriteError> root = xml::internal::WriteXmlEntity(rootHandle, options);
  if (!root.has_value()) {
    return Unexpected(std::move(root.error()));
  }
  out.append(root.value());
  return out;
}

Expected<std::string, xml::WriteError> WriteSvg(const SVGElement& element) {
  return element.withReadAccess([](DocumentReadAccess& access, EntityHandle handle) {
    xml::internal::XmlEntityWriteOptions options = SvgWriteOptions();
    options.rootNamespaceUri = xml::components::kSvgNamespaceUri;
    options.isInRootNamespace = &IsInSvgNamespace;
    options.inheritedNamespaceScope =
        access.registry().ctx().get<components::SVGDocumentContext>().rootEntity;
    return xml::internal::WriteXmlEntity(handle, options);
  });
}

}  // namespace donner::svg
