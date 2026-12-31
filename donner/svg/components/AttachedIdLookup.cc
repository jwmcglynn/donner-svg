#include "donner/svg/components/AttachedIdLookup.h"

#include <vector>

#include "donner/base/Utf8.h"
#include "donner/base/encoding/UrlDecode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"

namespace donner::svg::components {
namespace {

Entity FindAttachedEntityByIdInSubtree(Registry& registry, Entity root, const RcString& id) {
  if (root == entt::null || !registry.valid(root)) {
    return entt::null;
  }

  std::vector<Entity> stack;
  stack.push_back(root);
  while (!stack.empty()) {
    const Entity current = stack.back();
    stack.pop_back();
    if (current == entt::null || !registry.valid(current)) {
      continue;
    }

    if (const auto* idComponent = registry.try_get<IdComponent>(current);
        idComponent != nullptr && idComponent->id() == id &&
        IsEntityAttachedToDocument(registry, current)) {
      return current;
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (tree == nullptr) {
      continue;
    }

    // INVARIANT: Push right-to-left so popping preserves pre-order document traversal.
    for (Entity child = tree->lastChild(); child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).previousSibling()) {
      stack.push_back(child);
    }
  }

  return entt::null;
}

}  // namespace

Entity FindAttachedEntityById(Registry& registry, const RcString& id) {
  const auto* context = registry.ctx().find<const SVGDocumentContext>();
  if (context == nullptr) {
    return entt::null;
  }

  const Entity mappedEntity = context->getEntityById(id);
  if (IsEntityAttachedToDocument(registry, mappedEntity)) {
    return mappedEntity;
  }

  return FindFirstAttachedEntityById(registry, id);
}

Entity FindFirstAttachedEntityById(Registry& registry, const RcString& id) {
  const auto* context = registry.ctx().find<const SVGDocumentContext>();
  if (context == nullptr || !context->hasElementWithId(id)) {
    return entt::null;
  }
  return FindAttachedEntityByIdInSubtree(registry, context->rootEntity, id);
}

RcString DecodeFragmentId(std::string_view fragment) {
  const std::vector<uint8_t> bytes = UrlDecode(fragment);
  const std::string_view decoded(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  if (decoded.find('\0') != std::string_view::npos || !Utf8::IsValidString(decoded)) {
    return RcString();
  }
  return RcString(decoded);
}

Entity FindAttachedEntityByFragment(Registry& registry, const RcString& fragment) {
  const RcString id = DecodeFragmentId(fragment);
  return id.empty() ? Entity(entt::null) : FindAttachedEntityById(registry, id);
}

}  // namespace donner::svg::components
