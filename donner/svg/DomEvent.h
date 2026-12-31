#pragma once
/// @file

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/core/Event.h"

namespace donner::svg {

/**
 * State of the pointer for a mouse, pointer or wheel event. The names are those of the DOM.
 *
 * @see https://www.w3.org/TR/pointerevents3/#pointerevent-interface
 * @see https://www.w3.org/TR/uievents/#interface-wheelevent
 */
struct DomPointerData {
  Vector2d clientPosition;         ///< Position in canvas pixels.
  Vector2d documentPosition;       ///< Position in the user space of the root element's viewBox.
  int pointerId = 1;               ///< Identifies the pointer among those in use.
  RcString pointerType = "mouse";  ///< `mouse`, `pen` or `touch`.
  bool isPrimary = true;           ///< False for the second finger and later ones.
  int button = 0;                  ///< Button that changed: 0 left, 1 middle, 2 right, -1 for none.
  int buttons = 0;                 ///< Buttons that are down: 1 left, 2 right, 4 middle, added up.
  int detail = 0;                  ///< Number of clicks in a row, for the events of a button.
  bool ctrlKey = false;            ///< Whether the Ctrl key is down.
  bool shiftKey = false;           ///< Whether the Shift key is down.
  bool altKey = false;             ///< Whether the Alt or Option key is down.
  bool metaKey = false;            ///< Whether the Windows or Command key is down.
  Vector2d delta;                  ///< Distance to scroll in pixels, for `wheel`.
};

/// Properties of a new \ref DomEvent.
struct DomEventInit {
  bool bubbles = false;                   ///< Whether ancestors of the target get it on the way up.
  bool cancelable = false;                ///< Whether \ref DomEvent::preventDefault has an effect.
  std::optional<DomPointerData> pointer;  ///< State of the pointer, if it caused the event.
  std::optional<SVGElement> relatedTarget;  ///< The element that the pointer or the focus came
                                            ///< from or goes to.
  std::optional<std::int64_t> timeDetail;   ///< Repeat index or zero for animation timing events.
};

/**
 * An event that is sent to an element or to a document, and that listeners receive. It corresponds
 * to the `Event` interface of the DOM. The name can be any text, so that applications can define
 * their own events.
 *
 * ```cpp
 * button.addEventListener("click", [](DomEvent& event) {
 *   event.currentTarget()->setAttribute("fill", "red");
 * });
 *
 * DomEvent event("click", {.bubbles = true, .cancelable = true});
 * button.dispatchEvent(event);
 * ```
 *
 * To send the events of a mouse or another pointer, use
 * \ref donner::svg::DonnerController::dispatchPointerEvent.
 *
 * @see https://dom.spec.whatwg.org/#interface-event
 */
class DomEvent {
public:
  /// Part of the dispatch that is running, with the numbers of the DOM.
  enum class Phase : std::uint8_t {
    None = 0,       ///< The event is not being sent.
    Capturing = 1,  ///< On the way from the document down to the target.
    AtTarget = 2,   ///< At the target.
    Bubbling = 3,   ///< On the way from the target up to the document.
  };

  /**
   * Create an event.
   *
   * @param type Name of the event, such as `click`.
   * @param init Properties of the event.
   */
  explicit DomEvent(std::string_view type, DomEventInit init = {});

  /// An event has an identity, so it cannot be copied.
  DomEvent(const DomEvent&) = delete;
  /// An event has an identity, so it cannot be copied.
  DomEvent& operator=(const DomEvent&) = delete;
  /// Destructor.
  ~DomEvent();

  /// Name of the event. The reference is valid as long as the event.
  const RcString& type() const UTILS_LIFETIME_BOUND { return type_; }

  /// Whether ancestors of the target get the event on the way up.
  bool bubbles() const { return init_.bubbles; }

  /// Whether \ref preventDefault has an effect.
  bool cancelable() const { return init_.cancelable; }

  /// Element that the event was sent to. Empty if it was sent to the document, or not yet sent.
  /// For an instance of a `<use>` element, listeners of the referenced content see the element
  /// that was hit there, and all others see the `<use>` element. This applies again to each
  /// `<use>` element inside the content.
  std::optional<SVGElement> target() const { return target_; }

  /// Element whose listener runs. Empty for a listener of the document, or if none runs.
  std::optional<SVGElement> currentTarget() const { return currentTarget_; }

  /// For a move of the pointer or the focus, the element that it came from or goes to. If that is
  /// inside an instance of a `<use>` element, it is seen as for \ref target.
  std::optional<SVGElement> relatedTarget() const { return init_.relatedTarget; }

  /// State of the pointer, if it caused the event. The reference is valid as long as the event.
  const std::optional<DomPointerData>& pointer() const UTILS_LIFETIME_BOUND {
    return init_.pointer;
  }

  /// Detail for an animation timing event (`TimeEvent`), if this event is one.
  std::optional<std::int64_t> timeDetail() const { return init_.timeDetail; }

  /// Part of the dispatch that is running.
  Phase eventPhase() const { return phase_; }

  /// Do not send the event to further elements. The other listeners of this element still run.
  /// Declarative animations that wait for the event at a further element do not get it. They get it
  /// at this element, unless a listener with \ref EventListenerOptions::capture calls this.
  void stopPropagation() { propagationStopped_ = true; }

  /// Do not call any further listener. For declarative animations, this is the same as
  /// \ref stopPropagation.
  void stopImmediatePropagation();

  /// Ask the application not to do what it normally does after this event. Has no effect if the
  /// event is not \ref cancelable or the listener is \ref EventListenerOptions::passive.
  /// Declarative animations that wait for the event at \ref currentTarget do not get it either.
  void preventDefault();

  /// Whether a listener called \ref preventDefault.
  bool defaultPrevented() const { return status_->defaultPrevented; }

  /// What code that keeps something about an event can still read after the event ended. Other
  /// threads can read it as well.
  struct Status {
    std::atomic<bool> isDispatching = false;     ///< Whether the event is being sent.
    std::atomic<bool> defaultPrevented = false;  ///< See \ref DomEvent::defaultPrevented.
    std::atomic<bool> hasEnded = false;          ///< Whether the event was destroyed.
  };

  /// Get the status, which follows this event until its end. Every call returns the same one.
  std::shared_ptr<const Status> status() const { return status_; }

  /// Becomes true when something ends. Other threads can read it.
  using EndFlag = std::shared_ptr<const std::atomic<bool>>;

  /// While the event is sent, get the flag for the end of that. The events that
  /// \ref DonnerController sends for one input have the same one, which is set after the last.
  EndFlag input() const { return input_; }

private:
  friend class DocumentFocus;
  friend class DonnerController;
  friend class SVGDocument;
  friend class SVGElement;

  /// Sets its flag when it is destroyed.
  class EndSignal {
  public:
    EndSignal() = default;
    EndSignal(const EndSignal&) = delete;
    EndSignal& operator=(const EndSignal&) = delete;

    ~EndSignal() {
      if (flag_ != nullptr) {
        *flag_ = true;
      }
    }

    /// Get the flag, always the same one.
    EndFlag flag() {
      if (flag_ == nullptr) {
        flag_ = std::make_shared<std::atomic<bool>>(false);
      }
      return flag_;
    }

  private:
    std::shared_ptr<std::atomic<bool>> flag_;
  };

  /// Where to send an event.
  struct Destination {
    /// Element of the document. Empty for the document itself.
    std::optional<SVGElement> element;
    /// If \ref element is a `<use>` element, the elements of the referenced content that the event
    /// reaches before it, from the inside out. Includes the `<use>` elements in that content.
    std::vector<SVGElement> instances;

    /// The element that was hit.
    std::optional<SVGElement> innermost() const {
      return instances.empty() ? element : std::make_optional(instances.front());
    }

    /// Get the `<use>` elements that \ref innermost is inside of, from the outside in.
    std::vector<SVGElement> hosts() const;
  };

  /// The part of the way that is in one tree: in the document, or in the content of a `<use>`.
  struct Scope {
    std::optional<SVGElement> target;         ///< Value of \ref DomEvent::target there.
    std::optional<SVGElement> relatedTarget;  ///< Value of \ref DomEvent::relatedTarget there.
    /// Elements of the content of a `<use>` element, from the inside out. Empty in the document,
    /// where the event goes from \ref target to the document.
    std::vector<SVGElement> instances;
  };

  /// One element that the event reaches, or the document if \ref current is empty.
  struct Step {
    std::optional<SVGElement> current;        ///< Element whose listeners are called.
    std::optional<SVGElement> target;         ///< See \ref Scope::target.
    std::optional<SVGElement> relatedTarget;  ///< See \ref Scope::relatedTarget.
  };

  /**
   * Find the way of an event that is about a move between two elements.
   *
   * @param destination Where to send the event.
   * @param related The other end of the move. Its element is empty if there is none.
   * @param composed Whether the event leaves the content of a `<use>` element.
   * @return The scopes from the inside out. They end where both ends are the same `<use>` element,
   *   because the move is not visible there.
   */
  static std::vector<Scope> FindScopes(const Destination& destination, const Destination& related,
                                       bool composed);

  /**
   * Find the way of any other event.
   *
   * @param destination Where to send the event.
   * @param relatedTarget Value of \ref relatedTarget in every scope.
   */
  static std::vector<Scope> FindScopes(const Destination& destination,
                                       const std::optional<SVGElement>& relatedTarget);

  /**
   * Send this event to an element, or to the document if \p target is empty.
   *
   * @param documentState Document to send it in.
   * @param target Element to send it to.
   * @return See \ref SVGElement::dispatchEvent.
   */
  Expected<bool, DomError> dispatch(SVGDocumentHandle documentState,
                                    const std::optional<SVGElement>& target);

  /// \overload
  /// @param documentState Document to send it in.
  /// @param scopes Its way, with at least one scope.
  /// @param input Result of \ref input meanwhile.
  Expected<bool, DomError> dispatch(SVGDocumentHandle documentState, std::span<const Scope> scopes,
                                    EndFlag input);

  /// Get the elements that the event reaches, from the inside out. Empty if none has a listener and
  /// no animation waits for the event.
  std::vector<Step> path(DocumentState& documentState, std::span<const Scope> scopes) const;

  /// Runs the listeners of all \p steps, first those for the capturing phase.
  ///
  /// @return The elements at which animations get the event, from the target outwards.
  std::vector<SVGElement> runListeners(DocumentState& documentState, std::span<const Step> steps);

  /// Call the listeners of \p step for one phase. Returns whether one prevented the default action.
  bool invoke(DocumentState& documentState, const Step& step, bool capture);

  RcString type_;
  DomEventInit init_;
  std::optional<SVGElement> target_;
  std::optional<SVGElement> currentTarget_;
  Phase phase_ = Phase::None;
  bool inPassiveListener_ = false;
  bool propagationStopped_ = false;
  bool immediatePropagationStopped_ = false;
  bool preventedByCurrent_ = false;  ///< Whether a listener of the current step prevented it.
  std::shared_ptr<Status> status_ = std::make_shared<Status>();  ///< See \ref status.
  EndFlag input_;                                                ///< See \ref input.
};

/// Outputs the name of the phase.
std::ostream& operator<<(std::ostream& os, DomEvent::Phase phase);

}  // namespace donner::svg
