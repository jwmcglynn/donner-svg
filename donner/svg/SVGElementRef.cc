#include "donner/svg/SVGElementRef.h"

#include <utility>

#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/NodeLifetimeComponent.h"

namespace donner::svg {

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

Entity SVGElementRef::removedRoot(const SVGDocument& document) const {
  const DocumentReadAccess access = document.readAccess();
  const auto& lifetime =
      document.handle()->registry().get<components::NodeLifetimeComponent>(entity_);
  if (lifetime.isAttached()) {
    return entt::null;
  }
  return lifetime.detachedRoot != entt::null ? lifetime.detachedRoot : entity_;
}

std::size_t SVGElementRef::CountInTree(const SVGDocument& document, Entity removedRoot) {
  const DocumentReadAccess access = document.readAccess();
  std::size_t count = 0;
  donner::components::ForAllChildrenRecursive(
      EntityHandle(document.handle()->registry(), removedRoot), [&count](EntityHandle node) {
        if (const auto* lifetime = node.try_get<components::NodeLifetimeComponent>()) {
          count += lifetime->externalRefCount();
        }
      });
  return count;
}

}  // namespace donner::svg
