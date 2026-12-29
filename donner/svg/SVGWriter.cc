#include "donner/svg/SVGWriter.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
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

/// The nodes that \ref WriteSvg writes for a document with the root element \p root: the element,
/// and the comments and processing instructions next to it. The text needs no declarations, because
/// it is UTF-8 and has no references to entities.
std::vector<Entity> WrittenTopLevelNodes(const Registry& registry, Entity root) {
  const Entity parent = registry.get<donner::components::TreeComponent>(root).parent();
  if (parent == entt::null) {
    return {root};
  }
  std::vector<Entity> nodes;
  for (Entity child = registry.get<donner::components::TreeComponent>(parent).firstChild();
       child != entt::null;
       child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
    const auto* type = registry.try_get<xml::components::XMLNodeTypeComponent>(child);
    if (child == root ||
        (type != nullptr && (type->type() == xml::XMLNodeType::Comment ||
                             type->type() == xml::XMLNodeType::ProcessingInstruction))) {
      nodes.push_back(child);
    }
  }
  return nodes;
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
  for (const Entity node : WrittenTopLevelNodes(*rootHandle.registry(), rootHandle.entity())) {
    Expected<std::string, xml::WriteError> written =
        xml::internal::WriteXmlEntity(EntityHandle(*rootHandle.registry(), node), options);
    if (!written.has_value()) {
      return Unexpected(std::move(written.error()));
    }
    out.append(written.value());
  }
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
