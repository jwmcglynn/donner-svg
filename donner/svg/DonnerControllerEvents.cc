#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <ranges>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "donner/svg/DonnerController.h"
#include "donner/svg/components/NodeLifetimeComponent.h"
#include "donner/svg/components/accessibility/AccessibilitySystem.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/renderer/AnimationPresentation.h"
#include "donner/svg/renderer/RenderingContext.h"

namespace donner::svg {

namespace {

/// Values of `MouseEvent.buttons` for each value of `MouseEvent.button`.
constexpr std::array<int, 5> kButtonMasks = {1, 4, 2, 8, 16};

bool IsAttached(const SVGElement& element) {
  return element.withReadAccess([](DocumentReadAccess& access, EntityHandle handle) {
    return handle.valid() &&
           components::IsEntityAttachedToDocument(access.registry(), handle.entity());
  });
}

/// Get an element and its ancestors, from the inside out.
std::vector<SVGElement> InclusiveAncestors(const SVGElement& element) {
  std::vector<SVGElement> result;
  for (std::optional<SVGElement> current = element; current; current = current->parentElement()) {
    result.push_back(*current);
  }
  return result;
}

bool IsFocusable(const SVGElement& element) {
  return element.withReadAccess([](DocumentReadAccess&, EntityHandle handle) {
    return components::AccessibilitySystem().isFocusable(handle);
  });
}

bool IsRendered(const SVGDocument& document, const SVGElement& element) {
  const DocumentWriteAccess access = document.writeAccess();
  return components::RenderingContext(access.registry()).isRendered(element.entity());
}

/// Get the nearest element that a press on an element gives the focus to: a rendered link or
/// element with a `tabindex`.
std::optional<SVGElement> FocusTargetOf(const SVGDocument& document,
                                        std::optional<SVGElement> element) {
  while (element && !(IsFocusable(*element) && IsRendered(document, *element))) {
    element = element->parentElement();
  }
  return element;
}

/// Get the path from an element to the root of the content that a `<use>` element has now, from the
/// inside out. Empty if the element is not in that content.
std::vector<SVGElement> PathInContent(const SVGElement& element, const SVGElement& use) {
  const Entity root = use.withReadAccess([](DocumentReadAccess& access, EntityHandle handle) {
    return components::PresentedUseContent(access.registry(), handle.entity());
  });
  std::vector<SVGElement> result;
  for (std::optional<SVGElement> current = element; current; current = current->parentElement()) {
    result.push_back(*current);
    if (current->entity() == root) {
      return result;
    }
  }
  return {};
}

/// Get where the outermost content starts in a path through nested instances, which is not empty.
/// It is the part from the next `<use>` element, or from the innermost element, to the end.
std::size_t OutermostContent(std::span<const SVGElement> instances) {
  std::size_t begin = instances.size() - 1;
  while (begin > 0 && instances[begin].type() != ElementType::Use) {
    --begin;
  }
  return begin;
}

/// Get the current path to an element in the instance of a `<use>` element, after the document
/// changed.
/// @param use The outermost `<use>` element.
/// @param saved The earlier path, as in \ref DonnerController::PointerTarget::instancePath.
/// @return The path, empty if the innermost element is no longer in the instance.
std::vector<SVGElement> PathInInstance(const SVGElement& use, std::span<const SVGElement> saved) {
  std::vector<SVGElement> result;
  SVGElement host = use;
  while (!saved.empty()) {
    const std::size_t begin = OutermostContent(saved);
    const std::vector<SVGElement> path = PathInContent(saved[begin], host);
    if (path.empty()) {
      // INVARIANT: If a `<use>` element is gone, everything inside of it is gone too, even if it is
      // still in the document.
      return {};
    }
    result.insert(result.begin(), path.begin(), path.end());
    host = saved[begin];
    saved = saved.first(begin);
  }
  return result;
}

/// Get the current path to the innermost element of an earlier path that is still in the instance.
/// @see PathInInstance
std::vector<SVGElement> CurrentInstances(const SVGElement& use, std::span<const SVGElement> saved) {
  std::vector<SVGElement> result;
  while (result.empty() && !saved.empty()) {
    result = PathInInstance(use, saved);
    saved = saved.subspan(1);
  }
  return result;
}

bool IsButtonAction(DonnerController::PointerAction action) {
  return action == DonnerController::PointerAction::Down ||
         action == DonnerController::PointerAction::Up;
}

bool IsLeaving(DonnerController::PointerAction action) {
  return action == DonnerController::PointerAction::Leave ||
         action == DonnerController::PointerAction::Cancel;
}

/// Get the name of the pointer event for an action.
/// @param action What the pointer did, except leaving.
/// @param buttonsBefore Buttons that were down before.
/// @param buttons Buttons that are down now.
std::string_view PointerEventName(DonnerController::PointerAction action, int buttonsBefore,
                                  int buttons) {
  // SPEC: Pointer Events, section "Chorded button interactions": while a button is down, pressing
  // or releasing another one is a move of the pointer.
  if (action == DonnerController::PointerAction::Down && buttonsBefore == 0) {
    return "pointerdown";
  }
  if (action == DonnerController::PointerAction::Up && buttons == 0) {
    return "pointerup";
  }
  return "pointermove";
}

std::string_view MouseEventName(DonnerController::PointerAction action) {
  switch (action) {
    case DonnerController::PointerAction::Down: return "mousedown";
    case DonnerController::PointerAction::Up: return "mouseup";
    default: return "mousemove";
  }
}

/// Get the number of elements at the outer end of two instance paths that are the same.
std::size_t CommonInstances(const std::vector<SVGElement>& first,
                            const std::vector<SVGElement>& second) {
  std::size_t count = 0;
  while (count < first.size() && count < second.size() &&
         first[first.size() - 1 - count] == second[second.size() - 1 - count]) {
    ++count;
  }
  return count;
}

std::unordered_set<Entity> EntitiesOf(std::span<const SVGElement> elements) {
  std::unordered_set<Entity> result;
  for (const SVGElement& element : elements) {
    result.insert(element.entity());
  }
  return result;
}

DomPointerData MakePointerData(const SVGDocument& document, const Vector2d& point,
                               const DonnerController::PointerInput& input) {
  DomPointerData result;
  result.clientPosition = document.canvasFromDocumentTransform().transformPosition(point);
  result.documentPosition = point;
  result.pointerId = input.pointerId;
  result.pointerType = input.pointerType;
  result.isPrimary = input.isPrimary;
  result.ctrlKey = input.ctrlKey;
  result.shiftKey = input.shiftKey;
  result.altKey = input.altKey;
  result.metaKey = input.metaKey;
  return result;
}

DomEventInit BubblingInit(const DomPointerData& pointer,
                          std::optional<SVGElement> relatedTarget = std::nullopt) {
  return DomEventInit{.bubbles = true,
                      .cancelable = true,
                      .pointer = pointer,
                      .relatedTarget = std::move(relatedTarget)};
}

}  // namespace

/// Marks all events that are sent while it exists as caused by the same input.
class DonnerController::InputScope {
public:
  explicit InputScope(DonnerController& controller) : controller_(controller) {
    // INVARIANT: What a listener does belongs to the input that called the listener.
    // A copy that a listener made of the controller can have the flag of an input that ended.
    if (controller.input_ == nullptr || *controller.input_) {
      controller.input_ = end_.flag();
      isOutermost_ = true;
    }
  }

  ~InputScope() {
    if (isOutermost_) {
      controller_.input_.reset();
    }
  }

  InputScope(const InputScope&) = delete;
  InputScope& operator=(const InputScope&) = delete;

private:
  DonnerController& controller_;
  DomEvent::EndSignal end_;
  bool isOutermost_ = false;
};

DonnerController::EventTarget DonnerController::PointerPath::target() const {
  EventTarget result;
  const auto it = std::ranges::find_if(elements, IsAttached);
  if (it != elements.end()) {
    result.element = *it;
    if (it == elements.begin()) {
      result.instances = CurrentInstances(*it, instances);
    }
  }
  return result;
}

bool DonnerController::PointerPath::hasLostTarget(const EventTarget& current) const {
  const std::vector<SVGElement>& innermost = instances.empty() ? elements : instances;
  return !innermost.empty() && current.innermost() != innermost.front();
}

std::vector<DonnerController::EventTarget> DonnerController::PointerPath::targetsOutside(
    const PointerPath& other) const {
  std::vector<EventTarget> result;
  const std::unordered_set<Entity> otherElements = EntitiesOf(other.elements);
  for (const SVGElement& element : elements) {
    if (!otherElements.contains(element.entity())) {
      result.push_back(EventTarget{.element = element, .instances = {}});
    }
  }
  // INVARIANT: Compare the content of each `<use>` element on its own. The same element at another
  // depth is another instance of it.
  std::span<const SVGElement> rest = instances;
  std::span<const SVGElement> otherRest = other.instances;
  bool hasSameHost =
      std::ranges::equal(elements | std::views::take(1), other.elements | std::views::take(1));
  while (!rest.empty()) {
    const std::size_t begin = OutermostContent(rest);
    const std::size_t otherBegin =
        hasSameHost && !otherRest.empty() ? OutermostContent(otherRest) : otherRest.size();
    const std::unordered_set<Entity> otherContent = EntitiesOf(otherRest.subspan(otherBegin));
    std::vector<EventTarget> outside;
    for (std::size_t i = begin; i < rest.size(); ++i) {
      if (!otherContent.contains(rest[i].entity())) {
        outside.push_back(EventTarget{
            .element = elements.front(),
            .instances = {instances.begin() + static_cast<std::ptrdiff_t>(i), instances.end()}});
      }
    }
    result.insert(result.begin(), outside.begin(), outside.end());
    hasSameHost = otherBegin < otherRest.size() && rest[begin] == otherRest[otherBegin];
    rest = rest.first(begin);
    otherRest = otherRest.first(otherBegin);
  }
  return result;
}

DonnerController::PointerPath DonnerController::pathAt(const Vector2d& point) {
  // INVARIANT: Keep the access until the path is complete. Another thread could otherwise remove
  // what was hit in between, and no element would get the events.
  const DocumentWriteAccess access = document_.writeAccess();
  Registry& registry = access.registry();
  components::RenderingContext context(registry);
  std::optional<SVGElement> target;
  std::vector<SVGElement> instances;
  const auto resolve = [&](Entity hit) {
    target = HitTarget(registry, hit);
    if (target) {
      // SPEC: SVG 2, section 15.6 "The 'pointer-events' property": each text content element gets
      // the events for its own characters.
      const Entity content = context.textContentAt(hit, point);
      instances = AttachedInstancePath(registry, content);
      if (!registry.all_of<components::ShadowEntityComponent>(content)) {
        target = SVGElement(EntityHandle(registry, content));
      }
    }
    return target.has_value();
  };
  const Entity hit = context.findIntersecting(point);
  if (hit != entt::null && !resolve(hit)) {
    // INVARIANT: A hit without a graphics target does not hide the content below it, the same as in
    // findIntersecting().
    std::ignore = std::ranges::any_of(context.findAllIntersecting(point), resolve);
  }
  return PointerPath{.instances = std::move(instances),
                     .elements = InclusiveAncestors(target ? *target : document_.svgElement())};
}

bool DonnerController::send(std::string_view type, const EventTarget& target, DomEventInit init) {
  if (!target.element) {
    return true;
  }
  const std::vector<DomEvent::Scope> scopes = DomEvent::FindScopes(target, init.relatedTarget);
  return send(type, scopes, std::move(init));
}

bool DonnerController::send(std::string_view type, std::span<const DomEvent::Scope> scopes,
                            DomEventInit init) {
  if (scopes.empty()) {
    return true;
  }
  DomEvent event(type, std::move(init));
  return event.dispatch(document_.handle(), scopes, input_).value();
}

void DonnerController::sendMove(std::string_view type, const EventTarget& target,
                                const EventTarget& related, DomEventInit init) {
  if (target.element) {
    const bool composed = init.bubbles;
    send(type, DomEvent::FindScopes(target, related, composed), std::move(init));
  }
}

void DonnerController::sendMoveToEach(std::string_view type,
                                      const std::vector<EventTarget>& targets,
                                      const EventTarget& related, const DomEventInit& init) {
  for (const EventTarget& target : targets) {
    if (!IsAttached(target.element.value())) {
      continue;
    }
    const EventTarget current{.element = target.element,
                              .instances = PathInInstance(*target.element, target.instances)};
    if (current.innermost() == target.innermost()) {
      sendMove(type, current, related, init);
    }
  }
}

void DonnerController::sendBoundaryEvents(std::string_view prefix, const PointerPath& fromPath,
                                          const PointerPath& toPath,
                                          const DomPointerData& pointer) {
  const EventTarget from = fromPath.target();
  const EventTarget to = toPath.target();
  const bool isSameTarget = from.element == to.element && from.instances == to.instances;
  const bool stays = isSameTarget && !fromPath.hasLostTarget(from);
  // INVARIANT: Compare the saved paths too. If the element got another parent, the pointer is still
  // in it, but left the old parent and entered the new one.
  if (stays && fromPath.instances == toPath.instances && fromPath.elements == toPath.elements) {
    return;
  }

  const auto name = [&](std::string_view suffix) { return std::string(prefix).append(suffix); };
  const DomEventInit bubbling = BubblingInit(pointer);
  // SPEC: Pointer Events, sections 4.2.2 and 4.2.9: the events for entering and leaving do not
  // bubble, and are sent to each element that the pointer entered or left.
  const DomEventInit notBubbling{.pointer = pointer};
  // INVARIANT: Compare the saved paths here. An element that was moved into the path since then was
  // not entered, so it is not left either.
  std::vector<EventTarget> entered = toPath.targetsOutside(fromPath);
  std::ranges::reverse(entered);

  // SPEC: Pointer Events, section 4.1.3: if the last target was removed, the pointer counts as
  // being in the nearest ancestor that is left, and that element gets a new event for entering it.
  if (!isSameTarget) {
    sendMove(name("out"), from, to, bubbling);
  }
  sendMoveToEach(name("leave"), fromPath.targetsOutside(toPath), to, notBubbling);
  if (!stays) {
    // INVARIANT: Find the target again, because the listeners above can remove it. The pointer is
    // then in the nearest ancestor that is left, which can also be the element that it came from.
    const EventTarget over = toPath.target();
    if (over.element == from.element && over.instances == from.instances) {
      send(name("over"), over, BubblingInit(pointer, from.element));
    } else {
      sendMove(name("over"), over, from, bubbling);
    }
  }
  sendMoveToEach(name("enter"), entered, from, notBubbling);
}

DonnerController::PointerChange DonnerController::updatePointer(PointerAction action,
                                                                const Vector2d& point,
                                                                const PointerInput& input,
                                                                PointerPath path) {
  PointerChange change;
  change.to = std::move(path);
  PointerState& state = pointers_[input.pointerId];
  change.from = std::exchange(state.hoverPath, change.to);

  const int buttonsBefore = state.buttons;
  if (action == PointerAction::Down) {
    state.buttons |= kButtonMasks[input.button];
    state.pressPaths[input.button] = change.to;
  } else if (action == PointerAction::Up) {
    state.buttons &= ~kButtonMasks[input.button];
    change.pressed = std::exchange(state.pressPaths[input.button], PointerPath());
  }

  change.pointerEvent = PointerEventName(action, buttonsBefore, state.buttons);
  change.mouse = MakePointerData(document_, point, input);
  change.mouse.buttons = state.buttons;
  change.pointer = change.mouse;
  change.pointer.button = -1;
  if (IsButtonAction(action)) {
    change.pointer.button = input.button;
    change.mouse.button = input.button;
    change.mouse.detail = input.clickCount;
  }
  change.sendsMouseEvents = input.isPrimary && !state.mouseEventsPrevented;

  if (IsLeaving(action)) {
    pointers_.erase(input.pointerId);
  } else if (state.buttons == 0) {
    state.mouseEventsPrevented = false;
  }
  return change;
}

bool DonnerController::sendActionEvents(PointerAction action, const PointerInput& input,
                                        const PointerChange& change) {
  const bool pointerAllowed =
      send(change.pointerEvent, change.to.target(), BubblingInit(change.pointer));
  bool sendsMouseEvents = change.sendsMouseEvents;
  if (!pointerAllowed && change.pointerEvent == "pointerdown") {
    sendsMouseEvents = false;
    if (const auto it = pointers_.find(input.pointerId); it != pointers_.end()) {
      it->second.mouseEventsPrevented = true;
    }
  }
  const bool mouseAllowed = !sendsMouseEvents || send(MouseEventName(action), change.to.target(),
                                                      BubblingInit(change.mouse));
  // SPEC: Pointer Events, section "Attributes and default actions": preventing pointerdown also
  // prevents what mousedown does, which is to move the focus.
  if (action == PointerAction::Down && sendsMouseEvents && mouseAllowed) {
    // INVARIANT: A press on content that cannot take the focus takes the focus away. It does not
    // give it to the root element, although a call to focus() can.
    moveFocus(FocusTargetOf(document_, change.to.target().element));
  }
  return pointerAllowed && mouseAllowed;
}

DonnerController::PointerEventResult DonnerController::dispatchPointerEvent(
    PointerAction action, const Vector2d& point, const PointerInput& input) {
  if (!acceptsInput()) {
    return PointerEventResult();
  }
  return dispatchToPath(action, point, input, IsLeaving(action) ? PointerPath() : pathAt(point));
}

DonnerController::PointerEventResult DonnerController::dispatchPointerEvent(
    PointerAction action, const Vector2d& point, const PointerInput& input,
    const std::optional<PointerTarget>& target) {
  PointerPath path;
  if (!IsLeaving(action)) {
    if (target && IsAttached(target->element)) {
      path = pathInText(point, *target)
                 .value_or(PointerPath{.instances = target->instancePath,
                                       .elements = InclusiveAncestors(target->element)});
    } else {
      path.elements.push_back(document_.svgElement());
    }
  }
  return dispatchToPath(action, point, input, std::move(path));
}

std::optional<DonnerController::PointerPath> DonnerController::pathInText(
    const Vector2d& point, const PointerTarget& target) {
  const bool isInstance = !target.instancePath.empty();
  const SVGElement hit = isInstance ? target.instancePath.front() : SVGElement(target.element);
  if (hit.type() != ElementType::Text) {
    return std::nullopt;
  }
  PointerPath path = pathAt(point);
  if (isInstance ? path.elements.front() != target.element : !path.instances.empty()) {
    return std::nullopt;
  }
  const std::vector<SVGElement>& candidates = isInstance ? path.instances : path.elements;
  if (std::ranges::find(candidates, hit) == candidates.end()) {
    return std::nullopt;
  }
  return path;
}

DonnerController::PointerEventResult DonnerController::dispatchToPath(PointerAction action,
                                                                      const Vector2d& point,
                                                                      const PointerInput& input,
                                                                      PointerPath path) {
  if (!acceptsInput() ||
      (IsButtonAction(action) && (input.button < 0 || input.button >= kButtonCount))) {
    return PointerEventResult();
  }

  const InputScope inputScope(*this);
  // INVARIANT: The state is complete before the first event, and not used after it. A listener can
  // call this function again.
  const PointerChange change = updatePointer(action, point, input, std::move(path));
  PointerEventResult result;
  if (!change.to.elements.empty()) {
    result.target = change.to.elements.front();
  }

  if (action == PointerAction::Cancel) {
    send("pointercancel", change.from.target(),
         DomEventInit{.bubbles = true, .pointer = change.mouse});
  }
  sendBoundaryEvents("pointer", change.from, change.to, change.pointer);
  if (input.isPrimary) {
    // SPEC: Pointer Events, section 11.2: the mouse events for entering and leaving elements come
    // before the pointer event, so a listener for pointerdown cannot prevent them.
    sendBoundaryEvents("mouse", change.from, change.to, change.mouse);
  }
  if (IsLeaving(action)) {
    return result;
  }

  const bool allowed = sendActionEvents(action, input, change);
  result.defaultPrevented = IsButtonAction(action) && !allowed;
  if (action == PointerAction::Up) {
    sendEventsAfterRelease(point, input, change, result);
  }
  return result;
}

void DonnerController::sendEventsAfterRelease(const Vector2d& point, const PointerInput& input,
                                              const PointerChange& change,
                                              PointerEventResult& result) {
  // SPEC: Pointer Events, section 11.3: a pointer that cannot hover leaves before the click.
  if (change.mouse.buttons == 0 && input.pointerType == "touch") {
    dispatchPointerEvent(PointerAction::Leave, point, input);
  }
  if (input.isPrimary) {
    sendClick(change, input, result);
  }
}

DonnerController::PointerPath DonnerController::PointerPath::commonWith(
    const PointerPath& pressed) const {
  // SPEC: Pointer Events, section "The click, auxclick, and contextmenu events": the ancestors are
  // those at the time of the click, and an element that was removed has none in common.
  const EventTarget from = pressed.target();
  const EventTarget to = target();
  PointerPath common;
  if (!from.element || !to.element || pressed.hasLostTarget(from) || hasLostTarget(to)) {
    return common;
  }
  const std::unordered_set<Entity> pressedElements = EntitiesOf(InclusiveAncestors(*from.element));
  std::ranges::copy_if(
      InclusiveAncestors(*to.element), std::back_inserter(common.elements),
      [&](const SVGElement& element) { return pressedElements.contains(element.entity()); });
  if (from.element == to.element) {
    const std::size_t count = CommonInstances(from.instances, to.instances);
    common.instances.assign(to.instances.end() - static_cast<std::ptrdiff_t>(count),
                            to.instances.end());
  }
  return common;
}

std::optional<DonnerController::LinkHit> DonnerController::linkOfPath(
    const PointerPath& path, std::span<const SVGElement> instances) const {
  const auto graphics = std::ranges::find_if(
      path.elements, [](const SVGElement& element) { return element.isa<SVGGraphicsElement>(); });
  if (graphics == path.elements.end()) {
    return std::nullopt;
  }
  const DocumentReadAccess access = document_.readAccess();
  std::optional<LinkHit> link = LinkForTarget(graphics->cast<SVGGraphicsElement>(), instances);
  const auto text = std::ranges::find(path.elements, ElementType::Text, &SVGElement::type);
  if (link && text != path.elements.end()) {
    link->hitElement = text->cast<SVGGraphicsElement>();
  }
  return link;
}

std::optional<DonnerController::LinkHit> DonnerController::updateLink(
    std::optional<LinkHit> link) const {
  if (!link) {
    return std::nullopt;
  }
  const DocumentReadAccess access = document_.readAccess();
  std::optional<RcString> href = link->linkElement.href();
  if (!href) {
    return std::nullopt;
  }
  link->href = std::move(*href);
  link->target = link->linkElement.target();
  return link;
}

void DonnerController::sendClick(const PointerChange& change, const PointerInput& input,
                                 PointerEventResult& result) {
  // SPEC: Pointer Events, section "The click, auxclick, and contextmenu events": if the button was
  // pressed and released on different elements, the click goes to their nearest common ancestor.
  const PointerPath common = change.to.commonWith(change.pressed);
  if (common.elements.empty()) {
    return;
  }

  const EventTarget target = common.target();
  if (input.button != 0) {
    result.defaultPrevented |= !send("auxclick", target, BubblingInit(change.mouse));
    return;
  }
  // SPEC: DOM, section "Dispatching events": the element that a click activates is chosen before
  // the listeners run, so a listener that removes the clicked element does not cancel the link.
  const std::optional<LinkHit> link = linkOfPath(common, target.instances);
  if (send("click", target, BubblingInit(change.mouse))) {
    result.clicked = target.element;
    result.clickedLink = updateLink(link);
  } else {
    result.defaultPrevented = true;
  }
  if (input.clickCount == 2) {
    send("dblclick", common.target(), BubblingInit(change.mouse));
  }
}

bool DonnerController::dispatchWheelEvent(const Vector2d& point, const Vector2d& delta,
                                          const PointerInput& input) {
  if (!acceptsInput()) {
    return true;
  }
  DomPointerData data = MakePointerData(document_, point, input);
  data.delta = delta;
  if (const auto it = pointers_.find(input.pointerId); it != pointers_.end()) {
    data.buttons = it->second.buttons;
  }
  const InputScope inputScope(*this);
  return send("wheel", pathAt(point).target(), BubblingInit(data));
}

bool DonnerController::acceptsInput() const {
  const DocumentReadAccess access = document_.readAccess();
  return access.registry().ctx().get<components::ResourceManagerContext>().processingMode() ==
         ProcessingMode::DynamicInteractive;
}

bool DonnerController::canFocus(const SVGElement& element) const {
  // SPEC: SVG 2, section 15.7 (Focus): a non-rendered element can never receive focus.
  return acceptsInput() && element.belongsToRegistry(&document_.handle()->registry()) &&
         IsAttached(element) && (IsFocusable(element) || element == document_.svgElement()) &&
         IsRendered(document_, element);
}

bool DonnerController::focus(const SVGElement& element) {
  if (!canFocus(element)) {
    return false;
  }
  moveFocus(element);
  return focusedElement() == element;
}

void DonnerController::blur() {
  moveFocus(std::nullopt);
}

std::optional<SVGElement> DonnerController::focusedElement() const {
  return focused_ && IsAttached(*focused_) ? focused_ : std::nullopt;
}

void DonnerController::moveFocus(const std::optional<SVGElement>& next) {
  const std::optional<SVGElement> previous = focusedElement();
  if (previous == next) {
    // INVARIANT: focused_ does not keep an element that was removed. It would have the focus again
    // when it is inserted later, although blur() was called.
    focused_ = next;
    return;
  }

  const InputScope inputScope(*this);
  // SPEC: UI Events, section 3.3.2 (Focus Event Order): blur, focusout, focus, focusin. Only the
  // events that end in "in" and "out" bubble.
  const auto sendTo = [&](std::string_view type, const SVGElement& element, bool bubbles,
                          const std::optional<SVGElement>& related) {
    send(type, EventTarget{.element = element, .instances = {}},
         DomEventInit{.bubbles = bubbles, .relatedTarget = related});
  };
  // INVARIANT: No element has the focus while blur and focusout are sent. A listener that moves the
  // focus then sends no events to an element that never got it.
  focused_.reset();
  if (previous) {
    sendTo("blur", *previous, /*bubbles=*/false, next);
    sendTo("focusout", *previous, /*bubbles=*/true, next);
  }
  if (!next || focusedElement() || !canFocus(*next)) {
    return;
  }
  focused_ = next;
  sendTo("focus", *next, /*bubbles=*/false, previous);
  if (focusedElement() == next) {
    sendTo("focusin", *next, /*bubbles=*/true, previous);
  }
}

}  // namespace donner::svg
