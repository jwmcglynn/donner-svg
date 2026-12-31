#include "donner/svg/DocumentFocus.h"

#include <utility>
#include <vector>

#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/accessibility/AccessibilitySystem.h"
#include "donner/svg/components/events/FocusContext.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/renderer/RenderedElements.h"

namespace donner::svg {

namespace {

bool IsFocusable(EntityHandle element) {
  return components::AccessibilitySystem().isFocusable(element);
}

}  // namespace

bool AcceptsInput(const SVGDocument& document) {
  const DocumentReadAccess access = document.readAccess();
  return access.registry().ctx().get<components::ResourceManagerContext>().processingMode() ==
         ProcessingMode::DynamicInteractive;
}

DocumentFocus::DocumentFocus(SVGDocument document, DomEvent::EndFlag input)
    : document_(std::move(document)), input_(std::move(input)) {}

std::optional<SVGElement> DocumentFocus::element() const {
  // INVARIANT: Keep the access until the element holds the node, or another thread could free it.
  const DocumentReadAccess access = document_.readAccess();
  const Entity focused = components::FocusedElement(access.registry());
  return focused != entt::null
             ? std::make_optional(SVGElement(EntityHandle(access.registry(), focused)))
             : std::nullopt;
}

std::optional<SVGElement> DocumentFocus::targetOfPress(
    const std::optional<SVGElement>& pressed) const {
  if (!pressed) {
    return std::nullopt;
  }
  const DocumentWriteAccess access = document_.writeAccess();
  // INVARIANT: All ancestors of a rendered element are rendered.
  const Entity rendered = components::FindInnermostRendered(pressed->unsafeEntityHandle());
  std::optional<SVGElement> target =
      rendered != entt::null
          ? std::make_optional(SVGElement(EntityHandle(access.registry(), rendered)))
          : std::nullopt;
  while (target && !IsFocusable(target->unsafeEntityHandle())) {
    target = target->parentElement();
  }
  return target;
}

bool DocumentFocus::give(const SVGElement& next) {
  if (!canTake(next)) {
    return false;
  }
  moveTo(next);
  return element() == next;
}

void DocumentFocus::moveTo(const std::optional<SVGElement>& next) {
  const std::optional<SVGElement> previous = element();
  if (previous == next) {
    return;
  }
  // SPEC: UI Events, section 3.3.2 (Focus Event Order): blur, focusout, focus, focusin. Only the
  // events that end in "in" and "out" bubble.
  if (previous) {
    takeFrom(*previous, next);
  }
  if (!next) {
    return;
  }
  {
    const DocumentWriteAccess access = document_.writeAccess();
    if (element() || !canTake(*next)) {
      return;
    }
    access.registry().ctx().emplace<components::FocusContext>().focused = next->entity();
  }
  send("focus", *next, /*bubbles=*/false, previous);
  if (element() == next) {
    send("focusin", *next, /*bubbles=*/true, previous);
  }
}

void DocumentFocus::takeFrom(const SVGElement& previous, const std::optional<SVGElement>& next) {
  {
    const DocumentWriteAccess access = document_.writeAccess();
    if (element() != previous) {
      return;
    }
    // INVARIANT: No element has the focus while blur and focusout are sent. A listener that moves
    // the focus then sends no events to an element that never got it.
    components::ClearFocus(access.registry());
  }
  send("blur", previous, /*bubbles=*/false, next);
  send("focusout", previous, /*bubbles=*/true, next);
}

bool DocumentFocus::canTake(const SVGElement& element) const {
  if (!AcceptsInput(document_) || !element.belongsToRegistry(&document_.unsafeRegistry())) {
    return false;
  }
  const DocumentWriteAccess access = document_.writeAccess();
  const EntityHandle handle = element.unsafeEntityHandle();
  // SPEC: SVG 2, section 15.7 (Focus): a non-rendered element can never receive focus.
  return components::IsEntityAttachedToDocument(access.registry(), handle.entity()) &&
         (IsFocusable(handle) || element == document_.svgElement()) &&
         components::FindInnermostRendered(handle) == handle.entity();
}

void DocumentFocus::send(std::string_view type, const SVGElement& element, bool bubbles,
                         const std::optional<SVGElement>& related) {
  const std::vector<DomEvent::Scope> scopes =
      DomEvent::FindScopes(DomEvent::Destination{.element = element, .instances = {}}, related);
  DomEvent event(type, DomEventInit{.bubbles = bubbles, .relatedTarget = related});
  (void)event.dispatch(document_.handle(), scopes, input_ != nullptr ? input_ : end_.flag());
}

}  // namespace donner::svg
