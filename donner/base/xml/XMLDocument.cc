#include "donner/base/xml/XMLDocument.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <string_view>
#include <vector>

#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"

namespace donner::xml {

using components::XMLDocumentContext;
using components::XMLNamespaceContext;

namespace {

static_assert(XMLDocumentContext::kDefaultMaximumSourceEditTreeNodes ==
              XMLParser::Options::kDefaultMaximumElements);
static_assert(XMLDocumentContext::kDefaultMaximumSourceEditTreeDepth ==
              XMLParser::Options::kDefaultMaximumNestingDepth);
static_assert(XMLDocumentContext::kDefaultMaximumSourceEditTotalAttributes ==
              XMLParser::Options::kDefaultMaximumTotalAttributes);

bool IsSignificantTreeNode(const XMLNode& node) {
  if (node.type() != XMLNode::Type::Data) {
    return true;
  }
  const std::optional<RcString> value = node.value();
  return value.has_value() &&
         std::string_view(*value).find_first_not_of(" \t\r\n") != std::string_view::npos;
}

std::uint64_t CountLiveSignificantNodes(Registry& registry, Entity rootEntity) {
  if (rootEntity == entt::null || !registry.valid(rootEntity)) {
    return 0;
  }
  std::uint64_t count = 0;
  std::vector<Entity> stack;
  if (const auto* rootTree = registry.try_get<donner::components::TreeComponent>(rootEntity)) {
    for (Entity child = rootTree->firstChild(); child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
      stack.push_back(child);
    }
  }
  while (!stack.empty()) {
    const Entity entity = stack.back();
    stack.pop_back();
    std::optional<XMLNode> node = XMLNode::TryCast(EntityHandle(registry, entity));
    const XMLNode::Type type = node.has_value() ? node->type() : XMLNode::Type::Document;
    if (type != XMLNode::Type::Document && IsSignificantTreeNode(*node)) {
      ++count;
    }
    if (const auto* tree = registry.try_get<donner::components::TreeComponent>(entity)) {
      for (Entity child = tree->firstChild(); child != entt::null;
           child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
        stack.push_back(child);
      }
    }
  }
  return count;
}

}  // namespace

XMLDocument::XMLDocument() : registry_(std::make_shared<Registry>()) {
  registry_->ctx().emplace<donner::components::TreeMutationContext>();
  auto& ctx = registry_->ctx().emplace<XMLDocumentContext>(XMLDocumentContext::InternalCtorTag{});
  ctx.rootEntity = XMLNode::CreateDocumentNode(*this).entityHandle().entity();
  registry_->ctx().emplace<XMLNamespaceContext>(*registry_);
}

XMLDocument::XMLDocument(std::shared_ptr<Registry> registry) : registry_(std::move(registry)) {
  if (!registry_->ctx().contains<donner::components::TreeMutationContext>()) {
    registry_->ctx().emplace<donner::components::TreeMutationContext>();
  }
}

XMLDocument XMLDocument::CreateFromRegistry(std::shared_ptr<Registry> registry) {
  UTILS_RELEASE_ASSERT_MSG(registry != nullptr, "Cannot create XMLDocument from null registry");
  UTILS_RELEASE_ASSERT_MSG(registry->ctx().contains<XMLDocumentContext>(),
                           "Registry does not contain XMLDocumentContext");
  return XMLDocument(std::move(registry));
}

namespace internal {

XMLDocument EnsureXMLDocumentFromRegistry(std::shared_ptr<Registry> registry) {
  UTILS_RELEASE_ASSERT_MSG(registry != nullptr, "Cannot create XMLDocument from null registry");
  if (registry->ctx().contains<XMLDocumentContext>()) {
    return XMLDocument::CreateFromRegistry(std::move(registry));
  }
  XMLDocument doc(std::move(registry));
  auto& ctx =
      doc.registry_->ctx().emplace<XMLDocumentContext>(XMLDocumentContext::InternalCtorTag{});
  ctx.rootEntity = XMLNode::CreateDocumentNode(doc).entityHandle().entity();
  if (!doc.registry_->ctx().contains<XMLNamespaceContext>()) {
    doc.registry_->ctx().emplace<XMLNamespaceContext>(*doc.registry_);
  }
  return doc;
}

}  // namespace internal

XMLNode XMLDocument::root() const {
  return XMLNode(rootEntityHandle());
}

EntityHandle XMLDocument::rootEntityHandle() const {
  return EntityHandle(*registry_, registry_->ctx().get<XMLDocumentContext>().rootEntity);
}

bool XMLDocument::declaresDoctypeInternalSubset() const {
  return registry_->ctx().get<XMLDocumentContext>().declaredDoctypeInternalSubset;
}

void XMLDocument::setSourceEditTreeLimits(std::size_t maximumTreeNodes,
                                          std::size_t maximumTreeDepth) {
  auto& context = registry_->ctx().get<XMLDocumentContext>();
  context.maximumSourceEditTreeNodes = static_cast<std::uint64_t>(maximumTreeNodes);
  context.maximumSourceEditTreeDepth = static_cast<int>(
      std::min(maximumTreeDepth, static_cast<std::size_t>(std::numeric_limits<int>::max())));
}

std::uint64_t XMLDocument::remainingSourceEditTreeNodeBudget() const {
  const auto& ctx = registry_->ctx().get<XMLDocumentContext>();
  const std::uint64_t liveNodes = CountLiveSignificantNodes(*registry_, ctx.rootEntity);
  const std::uint64_t maximum = ctx.maximumSourceEditTreeNodes;
  return liveNodes < maximum ? maximum - liveNodes : 0;
}

Expected<std::string, WriteError> WriteXmlDocument(const XMLDocument& document) {
  return internal::WriteXmlEntity(document.rootEntityHandle());
}

}  // namespace donner::xml
