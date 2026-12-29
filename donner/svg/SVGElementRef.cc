#include "donner/svg/SVGElementRef.h"

#include <map>
#include <utility>

#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"

namespace donner::svg {

namespace {

/// Whether \p refCount references are the only thing that keeps the removed tree of \p root.
bool IsKeptOnlyBy(EntityHandle root, std::size_t refCount) {
  const Entity documentRoot =
      root.registry()->ctx().get<components::SVGDocumentContext>().rootEntity;
  std::size_t count = 0;
  bool containsDocumentRoot = false;
  donner::components::ForAllChildrenRecursive(root, [&](EntityHandle node) {
    containsDocumentRoot |= node.entity() == documentRoot;
    if (const auto* lifetime = node.try_get<components::NodeLifetimeComponent>()) {
      count += lifetime->externalRefCount();
    }
  });
  return count == refCount && !containsDocumentRoot;
}

}  // namespace

SVGElementRef::SVGElementRef(const SVGElement& element) : entity_(element.entity()) {
  element.withReadAccess([this](const DocumentReadAccess&, EntityHandle handle) {
    state_ = handle.get<components::NodeLifetimeComponent>().externalRefs.get();
  });
  components::NodeExternalRefState::Acquire(state_);
}

SVGElementRef::~SVGElementRef() {
  if (state_ != nullptr) {
    components::NodeExternalRefState::Release(state_);
  }
}

SVGElementRef::SVGElementRef(SVGElementRef&& other) noexcept
    : state_(std::exchange(other.state_, nullptr)),
      entity_(std::exchange(other.entity_, entt::null)) {}

SVGElementRef& SVGElementRef::operator=(SVGElementRef&& other) noexcept {
  std::swap(state_, other.state_);
  std::swap(entity_, other.entity_);
  return *this;
}

SVGElement SVGElementRef::get(const SVGDocument& document) const {
  UTILS_RELEASE_ASSERT_MSG(state_ != nullptr, "SVGElementRef was released");
  const DocumentReadAccess access = document.readAccess();
  return SVGElement::CreateFromEntityHandle(EntityHandle(document.handle()->registry(), entity_));
}

void SVGElementRef::release(const SVGDocument& document) {
  // INVARIANT: The element has to go last, because only its destructor frees a removed node.
  const SVGElement element = get(document);
  const SVGElementRef released = std::move(*this);
}

std::vector<std::vector<std::size_t>> SVGElementRef::RemovedTreesKeptOnlyBy(
    const SVGDocument& document, std::span<const SVGElementRef* const> refs) {
  const DocumentReadAccess access = document.readAccess();
  Registry& registry = document.handle()->registry();
  std::map<Entity, std::vector<std::size_t>> refsByRoot;
  for (std::size_t i = 0; i < refs.size(); ++i) {
    const Entity entity = refs[i]->entity_;
    const auto& lifetime = registry.get<components::NodeLifetimeComponent>(entity);
    if (!lifetime.isAttached()) {
      refsByRoot[lifetime.detachedRoot != entt::null ? lifetime.detachedRoot : entity].push_back(i);
    }
  }

  std::vector<std::vector<std::size_t>> result;
  for (auto& [root, tree] : refsByRoot) {
    if (IsKeptOnlyBy(EntityHandle(registry, root), tree.size())) {
      result.push_back(std::move(tree));
    }
  }
  return result;
}

}  // namespace donner::svg
