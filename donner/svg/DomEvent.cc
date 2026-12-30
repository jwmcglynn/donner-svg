#include "donner/svg/DomEvent.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <ranges>
#include <utility>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/events/EventListeners.h"

namespace donner::svg {

namespace {

Entity EntityOf(const std::optional<SVGElement>& target) {
  return target ? target->entity() : Entity(entt::null);
}

bool IsUse(const SVGElement& element) {
  return element.type() == ElementType::Use;
}

}  // namespace

DomEvent::DomEvent(std::string_view type, DomEventInit init)
    : type_(type), init_(std::move(init)) {}

DomEvent::~DomEvent() {
  status_->hasEnded = true;
}

void DomEvent::stopImmediatePropagation() {
  propagationStopped_ = true;
  immediatePropagationStopped_ = true;
}

void DomEvent::preventDefault() {
  if (init_.cancelable && !inPassiveListener_) {
    status_->defaultPrevented = true;
    preventedByCurrent_ = true;
  }
}

std::vector<SVGElement> DomEvent::Destination::hosts() const {
  std::vector<SVGElement> result;
  if (instances.empty()) {
    return result;
  }
  result.push_back(element.value());
  // INVARIANT: The innermost element is no host, also if it is a `<use>`: the event is for it, not
  // for its content.
  std::ranges::copy_if(instances | std::views::drop(1) | std::views::reverse,
                       std::back_inserter(result), IsUse);
  return result;
}

std::vector<DomEvent::Scope> DomEvent::FindScopes(const Destination& destination,
                                                  const std::optional<SVGElement>& relatedTarget) {
  const std::vector<SVGElement> hosts = destination.hosts();
  std::vector<Scope> result;
  auto begin = destination.instances.begin();
  for (std::size_t depth = hosts.size(); depth > 0; --depth) {
    const auto end = std::find_if(std::next(begin), destination.instances.end(), IsUse);
    result.push_back(
        Scope{.target = *begin, .relatedTarget = relatedTarget, .instances = {begin, end}});
    begin = end;
  }
  result.push_back(
      Scope{.target = destination.element, .relatedTarget = relatedTarget, .instances = {}});
  return result;
}

std::vector<DomEvent::Scope> DomEvent::FindScopes(const Destination& destination,
                                                  const Destination& related, bool composed) {
  const std::vector<SVGElement> hosts = destination.hosts();
  const std::vector<SVGElement> relatedHosts = related.hosts();
  const auto common =
      static_cast<std::size_t>(std::ranges::mismatch(hosts, relatedHosts).in1 - hosts.begin());

  std::vector<Scope> scopes = FindScopes(destination, std::nullopt);
  for (std::size_t i = 0; i < scopes.size(); ++i) {
    // SPEC: DOM, section 4.8 (Interface ShadowRoot), "retarget": each tree sees the other end as
    // the outermost element that is in the same tree or in one around it.
    const std::size_t depth = scopes.size() - 1 - i;
    const std::size_t visibleDepth = std::min(common, depth);
    scopes[i].relatedTarget =
        visibleDepth < relatedHosts.size() ? relatedHosts[visibleDepth] : related.innermost();
    // INVARIANT: The same element at another depth is another instance of it, or its original.
    if (visibleDepth == depth && scopes[i].relatedTarget == scopes[i].target) {
      scopes.resize(i);
    }
  }
  if (!composed && !scopes.empty()) {
    scopes.resize(1);
  }
  return scopes;
}

std::vector<DomEvent::Step> DomEvent::path(DocumentState& documentState,
                                           std::span<const Scope> scopes) const {
  const DocumentReadAccess access = documentState.read();
  Registry& registry = access.registry();
  const bool animates = components::AnimationSystem().mayWaitForEvent(registry, type_);
  if (!animates && !components::HasEventListeners(registry)) {
    return {};
  }
  std::vector<std::pair<Entity, const Scope*>> targets;
  for (const Scope& scope : scopes) {
    for (const SVGElement& element : scope.instances) {
      targets.emplace_back(element.entity(), &scope);
    }
    if (scope.instances.empty()) {
      for (const Entity entity : components::EventPath(registry, EntityOf(scope.target))) {
        targets.emplace_back(entity, &scope);
      }
    }
  }
  std::vector<Step> result;
  // INVARIANT: Keep the elements that have no listener if any other has one. That listener can add
  // more to them, which run if the event has not been there yet.
  if (animates || std::ranges::any_of(targets, [&](const auto& target) {
        return components::HasEventListener(registry, target.first, type_);
      })) {
    for (const auto& [entity, scope] : targets) {
      result.push_back(Step{entity != entt::null
                                ? std::make_optional(SVGElement(EntityHandle(registry, entity)))
                                : std::nullopt,
                            scope->target, scope->relatedTarget});
    }
  }
  return result;
}

Expected<bool, DomError> DomEvent::dispatch(SVGDocumentHandle documentState,
                                            const std::optional<SVGElement>& target) {
  EndSignal end;
  return dispatch(std::move(documentState),
                  FindScopes(Destination{.element = target, .instances = {}}, init_.relatedTarget),
                  end.flag());
}

Expected<bool, DomError> DomEvent::dispatch(SVGDocumentHandle documentState,
                                            std::span<const Scope> scopes, EndFlag input) {
  if (status_->isDispatching) {
    return Unexpected(DomError{DomErrorType::InvalidStateError, "The event is already being sent"});
  }
  // INVARIANT: Listeners run without access to the document. Otherwise one that changes the
  // document could wait forever for another thread that reads it.
  UTILS_RELEASE_ASSERT_MSG(!documentState->currentThreadHasAccess(),
                           "An event cannot be sent while this thread holds document access");

  const std::vector<Step> steps = path(*documentState, scopes);
  status_->isDispatching = true;
  input_ = std::move(input);
  const std::vector<SVGElement> observed = runListeners(*documentState, steps);

  phase_ = Phase::None;
  target_ = scopes.back().target;
  init_.relatedTarget = scopes.back().relatedTarget;
  currentTarget_.reset();
  status_->isDispatching = false;
  input_.reset();
  propagationStopped_ = false;
  immediatePropagationStopped_ = false;
  // INVARIANT: Animations get the event after the listeners, but at the elements that were found
  // before them. A listener can move or remove the target.
  if (!observed.empty()) {
    SVGDocument::CreateFromHandle(std::move(documentState))
        .dispatchAnimationEventToPath(type_, observed);
  }
  return !defaultPrevented();
}

std::vector<SVGElement> DomEvent::runListeners(DocumentState& documentState,
                                               std::span<const Step> steps) {
  // SPEC: DOM, section 2.9 (Dispatching events): all capturing listeners run before the others,
  // also at the target. A `<use>` element is a target too if the event is for its content.
  std::vector<bool> prevented(steps.size());
  for (std::size_t i = steps.size(); i > 0; --i) {
    const Step& step = steps[i - 1];
    phase_ = step.current == step.target ? Phase::AtTarget : Phase::Capturing;
    prevented[i - 1] = invoke(documentState, step, /*capture=*/true);
  }
  std::vector<SVGElement> observed;
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const Step& step = steps[i];
    const bool atTarget = step.current == step.target;
    // SPEC: SVG 2, section 15.2 (Supported events): animations get an event only in the bubbling
    // and target phases.
    if (!propagationStopped_ && (atTarget || init_.bubbles)) {
      phase_ = atTarget ? Phase::AtTarget : Phase::Bubbling;
      const bool preventedNow = invoke(documentState, step, /*capture=*/false);
      // SPEC: SVG 2, section 15.5.2 (Event processing): no animation gets the event at an element
      // that has a listener which called preventDefault().
      if (step.current && !prevented[i] && !preventedNow) {
        observed.push_back(*step.current);
      }
    }
  }
  return observed;
}

bool DomEvent::invoke(DocumentState& documentState, const Step& step, bool capture) {
  preventedByCurrent_ = false;
  if (propagationStopped_) {
    return false;
  }
  target_ = step.target;
  init_.relatedTarget = step.relatedTarget;
  currentTarget_ = step.current;
  const Entity entity = EntityOf(step.current);
  std::optional<RcString> attribute;
  std::vector<std::shared_ptr<const components::EventListener>> listeners;
  {
    const DocumentReadAccess access = documentState.read();
    if (!capture) {
      attribute = components::FindEventAttribute(access.registry(), entity, type_);
    }
    listeners = components::FindEventListeners(access.registry(), entity, type_, capture);
  }

  if (attribute) {
    documentState.scriptHost()->runEventAttribute(*this, *attribute);
    if (immediatePropagationStopped_) {
      return preventedByCurrent_;
    }
  }

  for (const auto& listener : listeners) {
    if (listener->options.once) {
      const DocumentWriteAccess access = documentState.write();
      if (!components::TakeEventListener(access.registry(), entity, listener->handle)) {
        continue;
      }
    } else {
      const DocumentReadAccess access = documentState.read();
      if (!components::HasEventListener(access.registry(), entity, listener->handle)) {
        continue;
      }
    }
    inPassiveListener_ = listener->options.passive;
    listener->callback(*this);
    inPassiveListener_ = false;
    if (immediatePropagationStopped_) {
      break;
    }
  }
  return preventedByCurrent_;
}

std::ostream& operator<<(std::ostream& os, DomEvent::Phase phase) {
  switch (phase) {
    case DomEvent::Phase::None: return os << "None";
    case DomEvent::Phase::Capturing: return os << "Capturing";
    case DomEvent::Phase::AtTarget: return os << "AtTarget";
    case DomEvent::Phase::Bubbling: return os << "Bubbling";
  }
  return os << "Phase(" << static_cast<int>(phase) << ")";
}

}  // namespace donner::svg
