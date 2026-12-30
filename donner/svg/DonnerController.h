#pragma once
/// @file

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/RcString.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGAElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/core/Cursor.h"
#include "donner/svg/core/HitTestMode.h"
#include "donner/svg/core/Stroke.h"
#include "donner/svg/core/VectorEffect.h"
#include "donner/svg/resources/CursorLoader.h"

namespace donner::svg {

/**
 * Provides hit-testing and spatial queries for an SVG document.
 *
 * Use DonnerController when you need to determine which element is at a given point (e.g., for
 * mouse interaction in a viewer). This supplements the DOM traversal API on \ref SVGElement with
 * geometry-aware queries.
 *
 * ```cpp
 * DonnerController controller(document);
 * if (auto element = controller.findIntersecting(Vector2d(100, 50))) {
 *   std::cout << "Hit: " << element->tagName() << "\n";
 * }
 * ```
 */
class DonnerController {
public:
  /// Character geometry resolved for one rendered text occurrence inside a `<use>`, in the user
  /// space of the text.
  struct TextOccurrenceGeometry {
    struct Character {
      Vector2d startPosition;
      Vector2d endPosition;
      Box2d extent;
      bool hasExtent = false;
    };
    std::vector<Character> characters;
    Box2d frame;
    Box2d inkBounds;
    double lineHeight = 0.0;
    double ascent = 0.0;
    double descent = 0.0;
    bool strokePainted = false;
    double strokeWidth = 0.0;
    VectorEffect vectorEffect = VectorEffect::None;
    StrokeLinecap strokeLinecap = StrokeLinecap::Butt;
    StrokeLinejoin strokeLinejoin = StrokeLinejoin::Miter;
    double strokeMiterlimit = 4.0;
  };

  struct OccurrenceComputedStyle {
    bool strokePainted = false;
    double strokeWidth = 0.0;
    VectorEffect vectorEffect = VectorEffect::None;
    StrokeLinecap strokeLinecap = StrokeLinecap::Butt;
    StrokeLinejoin strokeLinejoin = StrokeLinejoin::Miter;
    double strokeMiterlimit = 4.0;
  };
  struct OccurrenceGeometry {
    /// Path in the element's own user space.
    Path pathLocal;
    /// Maps \ref pathLocal to document coordinates, without the root `viewBox` and the other
    /// transforms from the document to the canvas.
    Transform2d worldFromGeometry;
    OccurrenceComputedStyle style;
  };
  /// The public hit target and the authored counterparts of any instantiated descendants.
  struct PointerTarget {
    SVGGraphicsElement element;
    std::vector<SVGElement> instancePath;
  };

  /// Immutable hit geometry for one rendered document state. No live layout access during queries.
  class HitTestSnapshot {
  public:
    /// Find the frontmost hit in the captured document geometry.
    /// @param point Point in document coordinates.
    /// @param strokeTolerance Distance outside a stroke or a thin fill that still hits it, in
    /// document coordinates, as for \ref DonnerController::findIntersecting.
    /// @return The frontmost hit target at \p point, resolved as for
    /// \ref DonnerController::findIntersecting, or \c std::nullopt when nothing is hit or the
    /// capture is incomplete.
    std::optional<SVGGraphicsElement> findIntersecting(const Vector2d& point,
                                                       double strokeTolerance = 0.0) const;
    /// Find the target and its instance event path in the captured geometry.
    /// @param point Point in document coordinates.
    /// @param strokeTolerance Distance outside a stroke or a thin fill that still hits it, as for
    /// \ref findIntersecting.
    std::optional<PointerTarget> pointerTargetAt(const Vector2d& point,
                                                 double strokeTolerance = 0.0) const;

    /// False when capture exceeded its resource budget; queries then fail closed.
    bool complete() const;

    /// Visit the immutable document-space hit bounds of each rendered occurrence. A `<use>`
    /// instance can contribute several boxes with the same public target. An incomplete capture
    /// yields no boxes.
    /// @param visitor Callback invoked with each rendered target and its document-space bounds.
    void visitTargetBounds(
        const std::function<void(const SVGGraphicsElement&, const Box2d&)>& visitor) const;

  private:
    friend class DonnerController;
    struct Impl;
    explicit HitTestSnapshot(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}
    std::shared_ptr<const Impl> impl_;
  };

  /// Capture current hit geometry and targets for interaction with the corresponding rendered
  /// frame. Targets resolve as for \ref findIntersecting, so they remain valid document elements
  /// after later render-tree rebuilds. Unlike \ref findIntersecting, a snapshot hits a `<text>` in
  /// the whole box around its glyphs, by the properties of the `<text>` itself.
  /// @return A snapshot; check \ref HitTestSnapshot::complete for budget exhaustion.
  std::shared_ptr<const HitTestSnapshot> captureHitTest();

  /**
   * Result of a successful \ref hitTestLink query: the enclosing \ref xml_a element that was hit,
   * its retained link target, and the concrete element under the point.
   */
  struct LinkHit {
    /// The enclosing `<a>` element whose content was hit.
    SVGAElement linkElement;

    /// The raw, unresolved link target as authored on the `<a>` element (`href` / `xlink:href`),
    /// for example `"#section"`, `"../other.svg"`, or `"https://example.com/"`. The embedding
    /// application is responsible for resolving this reference against the document base URL and
    /// performing any navigation; Donner returns the target verbatim and never navigates itself.
    RcString href;

    /// The painted graphics element or the authored `<use>` whose instance was hit, which is the
    /// element that \ref findIntersecting returns for the point. For a link inside a `<text>` it is
    /// the `<text>`, so it contains \ref linkElement instead of being inside it. An anchor within
    /// a `<use>` instance is also returned only through \ref linkElement.
    SVGGraphicsElement hitElement;

    /// Where the link asks to be opened, the `target` attribute of \ref linkElement, for example
    /// `"_blank"`. \c std::nullopt if it is missing or empty, which means the same as `"_self"`.
    std::optional<RcString> target;
  };

  /**
   * Create a controller for the given document.
   *
   * @param document The SVG document to query.
   */
  explicit DonnerController(SVGDocument document);

  /**
   * Finds the topmost rendered element (a shape, an `<image>`, or a `<text>` element when text
   * support is enabled) whose rendered area contains the given point.
   *
   * The point is in document coordinates: the user space of the root `<svg>` element's viewBox.
   * To hit-test a canvas pixel, map it through the inverse of
   * \ref SVGDocument::canvasFromDocumentTransform first. Returns the last-painted (topmost)
   * matching element.
   *
   * Content rendered by a `<use>` element resolves to that `<use>` element (the outermost one for
   * nested `<use>` instances), matching SVG 2 event retargeting for `<use>` instances. Pattern,
   * mask and marker content is painted as part of the element that references it and is never
   * returned.
   *
   * A `<text>` is hit where one of its characters is, spaces and the spacing after a character
   * included. The `pointer-events`, `visibility` and paint of the element that owns the character
   * decide, so a `<tspan>` can receive events in a `<text>` that does not. EditorSelection hits a
   * visible text in the whole box around its glyphs.
   *
   * @param point Position in document coordinates.
   * @param mode SVG event targeting by default; EditorSelection ignores pointer-events while
   * retaining visible painted geometry. Neither mode changes the document's properties.
   * @param strokeTolerance Distance outside a stroke that still hits it, in document coordinates.
   *   Must be finite and non-negative; any other value counts as zero. A fill is also hit from this
   *   distance, but no further away than a tenth of a unit of its path.
   * Lets an editor keep thin lines and thin fills selectable.
   * @return The topmost intersecting element, or \c std::nullopt if no element is hit.
   */
  std::optional<SVGGraphicsElement> findIntersecting(
      const Vector2d& point, HitTestMode mode = HitTestMode::SvgPointerEvents,
      double strokeTolerance = 0.0);

  /**
   * Return every painted element intersecting \p point, front to back.
   *
   * This supports scoped editor hit testing without allowing an element
   * outside the active scope to occlude an eligible descendant. Targets resolve as for
   * \ref findIntersecting, and each element is reported once, at its frontmost hit.
   *
   * @param point Position in document coordinates, as for \ref findIntersecting.
   * @param mode Hit eligibility policy, with the same semantics as findIntersecting.
   * @param strokeTolerance Distance outside a stroke or a thin fill that still hits it, in document
   *   coordinates, as for \ref findIntersecting.
   * @return Intersecting elements, topmost first, or an empty vector if no element is hit.
   */
  std::vector<SVGGraphicsElement> findAllIntersecting(
      const Vector2d& point, HitTestMode mode = HitTestMode::SvgPointerEvents,
      double strokeTolerance = 0.0);

  /**
   * Returns the inherited CSS cursor value for the topmost interactive element at a point. Over
   * text, this is the element that owns the character there, such as a `<tspan>`. Relative cursor
   * URLs (in `url()` and `image-set()`) are resolved against the declaring imported stylesheet URL
   * and, when \ref SVGDocument::Settings::documentUrl is set, against the document base URL. An
   * `image-set()` is returned with all its options, without choosing one.
   *
   * @param point Position in document coordinates, as for \ref findIntersecting.
   * @return Ordered image candidates and keyword fallback, or `std::nullopt` when no element is
   * hit.
   */
  std::optional<Cursor> cursorAt(const Vector2d& point);

  /**
   * Resolves the cursor at \p point by fetching and decoding candidate images with \ref
   * CursorLoader (strict decoded-frame byte and dimension caps) and mapping the fallback keyword to
   * a \ref PlatformCursor.
   *
   * Document access is released before invoking the document's resource loader. In secure
   * processing modes (`SecureStatic` / `SecureAnimated`), external URLs are never fetched while
   * `data:` URLs remain allowed.
   *
   * @param point Position in document coordinates, as for \ref findIntersecting.
   * @param options Scale factor, optional MIME/SVG hooks, and caps clamped to \ref CursorLoader
   *   ceilings.
   * @return Resolved cursor image (if any candidate succeeded) plus fallback keyword and platform
   *   cursor, or `std::nullopt` when no element is hit.
   */
  std::optional<ResolvedCursor> resolveCursorAt(const Vector2d& point,
                                                CursorLoaderOptions options = {});

  /**
   * Finds the hyperlink (\ref xml_a) at the given point, if any, resolving the enclosing-`<a>`
   * semantics from the SVG linking model (https://www.w3.org/TR/SVG2/linking.html#Links).
   *
   * The embedding application drives this query directly from its own pointer events, so the same
   * call serves both link activation (on click / tap) and link affordances (on hover, e.g. a
   * pointer-cursor change, hover highlight, or tooltip). Donner intentionally exposes a stateless
   * query rather than registering navigation callbacks: it has no event loop and never navigates,
   * so the application keeps full control over what a hover versus a click does with the returned
   * target.
   *
   * Hit resolution uses the same geometry as \ref findIntersecting, so it honors `pointer-events`,
   * `visibility`, `display`, paint-order, transforms, and per-shape fill/stroke geometry, and it is
   * independent of the active renderer (TinySkia or Geode). A point that lands on any descendant of
   * an `<a>` resolves to that `<a>` (the nearest ancestor `<a>` with a link target), matching the
   * SVG requirement that the whole subtree of a link is clickable. If the topmost painted element
   * at the point is not inside any `<a>`, no link is returned even when a lower, occluded element
   * would have been linked.
   *
   * The point is in document coordinates (the user space of the root `<svg>` element's viewBox),
   * identical to \ref findIntersecting.
   *
   * Resolution follows the document-tree ancestor chain. Inside a hit `<text>` it starts at the
   * element that owns the character whose cell is under the point, so an inline `<a>` resolves over
   * its own text, spaces included, and wins over a link around the `<text>`. The cell spans the
   * character's advance, the spacing after it, and the font's ascent and descent. A character whose
   * element has `pointer-events="none"`, or whose value requires it to be visible or painted when
   * it is not, is skipped, and so is one that a `clip-path` hides at the point. A point on no such
   * character, such as in a gap made by `dx`, does not hit the `<text>`, except with
   * `pointer-events="bounding-box"`, where it resolves to a link around the whole `<text>`, if any.
   * The work per query for text on a path with `method="stretch"` is limited. If the search reaches
   * the limit before it finds such a character, the `<text>` is not hit either. For a `<use>`
   * hit, the nearest link in the instantiated branch takes precedence over links wrapping the
   * `<use>`.
   *
   * ```cpp
   * DonnerController controller(document);
   * if (auto link = controller.hitTestLink(cursorPosition)) {
   *   // On hover: show a pointer cursor / highlight link->linkElement.
   *   // On click: navigate to link->href (the app resolves and follows it).
   *   app.openUrl(link->href);
   * }
   * ```
   *
   * @param point Position in document coordinates.
   * @return The enclosing link, its raw target, and the hit element, or \c std::nullopt if no link
   *   is at the point.
   */
  std::optional<LinkHit> hitTestLink(const Vector2d& point);

  /// Resolve the nearest link for a captured pointer target while holding document access.
  static std::optional<LinkHit> LinkForTarget(const SVGGraphicsElement& target,
                                              std::span<const SVGElement> instancePath);

  /// What a pointer did, see \ref dispatchPointerEvent.
  enum class PointerAction : std::uint8_t {
    Move,    ///< It moved, or the content below it changed.
    Down,    ///< A button was pressed, or a finger touched the screen.
    Up,      ///< A button was released, or a finger left the screen.
    Cancel,  ///< The system took over the pointer, for example to scroll. No click follows.
    Leave,   ///< It left the area in which the document is shown.
  };

  /// A pointer and the keys that are held. The defaults are those of a mouse.
  struct PointerInput {
    int pointerId = 1;               ///< Identifies the pointer among those in use.
    RcString pointerType = "mouse";  ///< `mouse`, `pen` or `touch`.
    bool isPrimary = true;           ///< False for the second finger and later ones.
    int button = 0;         ///< Button that was pressed or released: 0 left, 1 middle, 2 right,
                            ///< 3 back, 4 forward.
    int clickCount = 1;     ///< Number of clicks in a row that this is part of, as the system
                            ///< counts them. 2 sends `dblclick`.
    bool ctrlKey = false;   ///< Whether the Ctrl key is down.
    bool shiftKey = false;  ///< Whether the Shift key is down.
    bool altKey = false;    ///< Whether the Alt or Option key is down.
    bool metaKey = false;   ///< Whether the Windows or Command key is down.
  };

  /// What happened to the events of a pointer.
  struct PointerEventResult {
    /// Element below the pointer. Empty after \ref PointerAction::Leave and
    /// \ref PointerAction::Cancel, and if nothing was sent.
    std::optional<SVGElement> target;
    /// Element that was clicked, if a listener did not prevent the default action.
    std::optional<SVGElement> clicked;
    /// The link that \ref clicked is or belongs to. An application that opens links can do so now.
    std::optional<LinkHit> clickedLink;
    /// Whether a listener prevented the default action of pressing or releasing the button.
    bool defaultPrevented = false;
  };

  /**
   * Send the DOM events for an action of a pointer: `pointerdown`, `mousedown`, `click` and so on,
   * and the events for entering and leaving elements. They reach the listeners from
   * \ref donner::svg::SVGElement::addEventListener, and start or end declarative animations. Use
   * this instead of \ref donner::svg::SVGDocument::dispatchMouseEvent.
   *
   * The events go to the element at \p point, as for \ref findIntersecting, or to the root element
   * if nothing is there. Inside a `<text>` they go to the element that owns the character, as for
   * \ref hitTestLink. The controller remembers where each pointer was and which buttons are
   * down, so keep one controller per document. A listener must not destroy it or assign another
   * controller to it.
   *
   * For an instance of a `<use>` element, the events reach the listeners of the referenced elements
   * first, then the `<use>` element and its ancestors. \ref DomEvent::currentTarget is then the
   * referenced element itself, so changing it changes every instance.
   *
   * Nothing is sent if the \ref ProcessingMode of the document is not
   * \ref ProcessingMode::DynamicInteractive. This also applies to \ref dispatchWheelEvent and
   * \ref focus.
   *
   * Pressing a button moves the focus as \ref focus does, to the nearest element that can take it.
   * A listener prevents this through `mousedown` or `pointerdown`. Preventing `pointerdown` also
   * prevents the `mousedown`, `mousemove` and `mouseup` events until all buttons are up, but not
   * the click.
   *
   * Differences from a browser:
   * - There is no pointer capture. A finger that moves off an element sends its next events to the
   *   element below it.
   * - `contextmenu`, the events of drag and drop, and the extra `mousemove` before a tap are not
   *   sent. After \ref PointerAction::Cancel there is no `mouseup`.
   * - A button that is held during \ref PointerAction::Leave counts as released, without an event.
   * - Each primary pointer has its own position for the mouse events.
   * - Inside an instance of a `<use>` element, only the `<use>` and its ancestors can take the
   *   focus. If an element in an instance is removed and the pointer is then over its parent, the
   *   `<use>` receives another `mouseover`.
   * - An element that was removed and inserted again before the next action counts as if it had
   *   stayed.
   * - If a listener sends an action of the same pointer, the remaining events of the first action
   *   follow afterwards, also after \ref PointerAction::Leave or \ref PointerAction::Cancel.
   *
   * @pre In \ref donner::svg::ThreadingMode::ConcurrentDom, this thread does not hold access to the
   * document. This applies to every function here that sends events.
   *
   * @param action What the pointer did.
   * @param point Position in document coordinates, as for \ref findIntersecting. Not used for
   *   \ref PointerAction::Leave.
   * @param input The pointer and the keys that are held.
   * @return What happened. Nothing is sent for a button that the DOM does not know.
   * @see https://www.w3.org/TR/pointerevents3/
   */
  PointerEventResult dispatchPointerEvent(PointerAction action, const Vector2d& point,
                                          const PointerInput& input);

  /**
   * \overload
   *
   * For an application that shows frames later than it changes the document. The events go to what
   * was at the position in the frame that the user saw, not to what is there now. The frame has a
   * `<text>` in the whole box around its glyphs, by the properties of the `<text>` itself. If one
   * of its characters is there now, the events go to the element that owns it, such as a `<tspan>`,
   * and otherwise to the `<text>`.
   *
   * @param action What the pointer did.
   * @param point Position in document coordinates.
   * @param input The pointer and the keys that are held.
   * @param target Result of \ref HitTestSnapshot::pointerTargetAt for the frame. If it is empty or
   *   was removed from the document, the events go to the root element.
   */
  PointerEventResult dispatchPointerEvent(PointerAction action, const Vector2d& point,
                                          const PointerInput& input,
                                          const std::optional<PointerTarget>& target);

  /// \overload For a mouse, without any key.
  PointerEventResult dispatchPointerEvent(PointerAction action, const Vector2d& point) {
    return dispatchPointerEvent(action, point, PointerInput());
  }

  /**
   * Send a `wheel` event to the element at a position, as for \ref dispatchPointerEvent, or to the
   * root element if nothing is there.
   *
   * @param point Position in document coordinates, as for \ref findIntersecting.
   * @param delta Distance to scroll, in pixels.
   * @param input The pointer and the keys that are held. The button is not used.
   * @return False if a listener prevented the default action, which is to scroll.
   */
  bool dispatchWheelEvent(const Vector2d& point, const Vector2d& delta, const PointerInput& input);

  /**
   * Move the focus to an element, and send `blur` and `focusout` to the element that had it and
   * `focus` and `focusin` to the new one. Does nothing if the element already has the focus.
   *
   * An element that is hidden while it has the focus keeps it until a press or a call moves the
   * focus.
   *
   * @param element Element of the document that is the root element, a link, or has a `tabindex`.
   *   It has to be rendered, but not to be visible.
   * @return False if the element cannot take the focus, or if a listener moved the focus on.
   */
  bool focus(const SVGElement& element);

  /// Take the focus from the element that has it, if any, and send `blur` and `focusout` to it.
  void blur();

  /// Element that has the focus. Empty if there is none, or while it is not in the document.
  std::optional<SVGElement> focusedElement() const;

  /// Find the shadow hit path for one particular instance, ignoring other canvas objects.
  /// @param point Document-space pointer position.
  /// @param use The authored instance to hit-test.
  /// @param scope The authored editing scope within the instance.
  /// @param strokeTolerance Distance outside a stroke or a thin fill that still hits it, in
  /// document coordinates, as for \ref findIntersecting.
  std::vector<SVGElement> hitTestUseContent(const Vector2d& point, const SVGGraphicsElement& use,
                                            const SVGElement& scope, double strokeTolerance = 0.0);

  /// Find every painted object at a document point inside the isolated instance and source scope,
  /// front to back. Nested instances retain their authored identity.
  /// @param point Document-space pointer position.
  /// @param use The authored instance to hit-test.
  /// @param scope The authored editing scope within the instance.
  /// @param strokeTolerance Distance outside a stroke or a thin fill that still hits it, in
  /// document coordinates, as for \ref findIntersecting.
  std::vector<SVGGraphicsElement> findAllInUse(const Vector2d& point, const SVGGraphicsElement& use,
                                               const SVGElement& scope,
                                               double strokeTolerance = 0.0);

  /// Find authored elements of an isolated use under a document-space marquee.
  std::vector<SVGGraphicsElement> hitTestUseContentRect(const Box2d& rect,
                                                        const SVGGraphicsElement& use,
                                                        const SVGElement& scope);

  /// Measure authored text using the inherited styles of one rendered `<use>` occurrence.
  std::optional<TextOccurrenceGeometry> textOccurrenceGeometry(const SVGGraphicsElement& use,
                                                               const SVGTextElement& text);

  /// Snapshot computed styles for authored elements in one rendered `<use>` occurrence.
  std::vector<std::optional<OccurrenceComputedStyle>> occurrenceComputedStyles(
      const SVGGraphicsElement& use, std::span<const SVGElement> elements);

  /// Per-element geometry instantiated for one rendered `<use>` occurrence, placed in document
  /// coordinates.
  std::vector<std::vector<OccurrenceGeometry>> occurrenceGeometries(
      const SVGGraphicsElement& use, std::span<const SVGElement> elements);

  /// Document-space bounds of authored elements as instantiated inside one rendered `<use>`.
  std::vector<std::optional<Box2d>> occurrenceWorldBounds(const SVGGraphicsElement& use,
                                                          std::span<const SVGElement> elements);
  /// Requested content bounds in document coordinates, in active-then-shared occurrence order.
  std::vector<std::optional<Box2d>> sharedOccurrenceWorldBounds(
      const SVGGraphicsElement& use, std::span<const SVGElement> elements);

private:
  /// Resolve a rendered hit to the document-tree graphics element that receives its events. Hits
  /// on `<use>` content resolve to the `<use>` element, which outlives the shadow tree rebuilt with
  /// the render tree.
  /// @param registry Document registry. @param hit Entity returned by the render-tree hit test.
  static std::optional<SVGGraphicsElement> HitTarget(Registry& registry, Entity hit);

  static std::vector<SVGElement> AttachedInstancePath(Registry& registry, Entity hit);

  static std::vector<SVGGraphicsElement> ScopedInstanceTargets(Registry& registry,
                                                               std::span<const Entity> hits,
                                                               const SVGElement& scope);
  static constexpr int kButtonCount = 5;  //!< Mouse buttons that the DOM knows.

  /// Where to send an event. Without an element, nothing is sent.
  using EventTarget = DomEvent::Destination;

  /// What was below a pointer. Empty if nothing was.
  struct PointerPath {
    /// See \ref PointerTarget::instancePath.
    std::vector<SVGElement> instances;
    /// The element that was hit and its ancestors, from the inside out.
    std::vector<SVGElement> elements;

    /// Get the innermost element that is still there, with its current path inside of an instance.
    EventTarget target() const;

    /// Return whether what was hit is gone, so that \p current, the result of \ref target, is an
    /// ancestor of it. The content of an instance is also gone if the `<use>` element got another
    /// reference, or if it was moved out of the referenced element.
    bool hasLostTarget(const EventTarget& current) const;

    /// Get what this path has and another one does not, from the inside out.
    std::vector<EventTarget> targetsOutside(const PointerPath& other) const;

    /// Get the current path of the nearest ancestor that this target and the pressed one have in
    /// common, so that a click goes there. Empty if there is none, or if one of the targets is
    /// gone.
    PointerPath commonWith(const PointerPath& pressed) const;
  };

  /// What is known about a pointer from its last action.
  struct PointerState {
    PointerPath hoverPath;  ///< What was below the pointer.
    /// For each button that is down, what was below the pointer when it was pressed.
    std::array<PointerPath, kButtonCount> pressPaths;
    int buttons = 0;  ///< Buttons that are down, as in \ref DomPointerData::buttons.
    /// Whether a listener prevented the mouse events until all buttons are up.
    bool mouseEventsPrevented = false;
  };

  /// What one action of a pointer changes, and the events for it.
  struct PointerChange {
    PointerPath from;  ///< What was below the pointer before.
    PointerPath to;    ///< What is below it now.
    PointerPath
        pressed;  ///< For a released button, what was below the pointer when it was pressed.
    DomPointerData pointer;         ///< Data for the pointer events.
    DomPointerData mouse;           ///< Data for the mouse events and clicks.
    std::string_view pointerEvent;  ///< Name of the pointer event.
    bool sendsMouseEvents = false;  ///< Whether mouse events follow the pointer event.
  };

  /// Get what is at a position: the frontmost element, or the root element if there is none.
  PointerPath pathAt(const Vector2d& point);

  /// Get what is at a position if \p target, a target in an earlier frame, is a `<text>` that is
  /// still there. The result then starts with the element that owns the character.
  std::optional<PointerPath> pathInText(const Vector2d& point, const PointerTarget& target);

  /**
   * Send one event to listeners and to the declarative animations that wait for it.
   *
   * @param type Name of the event.
   * @param target Where to send it. If it is empty, nothing is sent.
   * @param init Properties of the event.
   * @return False if a listener prevented the default action.
   */
  bool send(std::string_view type, const EventTarget& target, DomEventInit init);

  /// \overload
  /// @param type Name of the event.
  /// @param scopes Its way. If it is empty, nothing is sent.
  /// @param init Properties of the event.
  bool send(std::string_view type, std::span<const DomEvent::Scope> scopes, DomEventInit init);

  /**
   * Send the events for leaving and entering elements.
   *
   * @param prefix `pointer` or `mouse`, the start of the names of the events.
   * @param fromPath What was below the pointer before.
   * @param toPath What is below it now.
   * @param pointer State of the pointer.
   */
  void sendBoundaryEvents(std::string_view prefix, const PointerPath& fromPath,
                          const PointerPath& toPath, const DomPointerData& pointer);

  /**
   * Send one of the events for entering and leaving elements.
   *
   * @param type Name of the event.
   * @param target Where to send it.
   * @param related The other end of the move.
   * @param init Properties of the event. Only `pointerover`, `pointerout` and so on bubble, and
   *   only they leave the content of a `<use>` element.
   */
  void sendMove(std::string_view type, const EventTarget& target, const EventTarget& related,
                DomEventInit init);

  /// Call \ref sendMove for each target that is still there.
  void sendMoveToEach(std::string_view type, const std::vector<EventTarget>& targets,
                      const EventTarget& related, const DomEventInit& init);

  /// Send the events for an action of a pointer.
  /// @param action What the pointer did.
  /// @param point Position in document coordinates.
  /// @param input The pointer and the keys that are held.
  /// @param path What is at the position. Empty if the pointer left.
  PointerEventResult dispatchToPath(PointerAction action, const Vector2d& point,
                                    const PointerInput& input, PointerPath path);

  /// Update the state of a pointer for an action, without sending events.
  PointerChange updatePointer(PointerAction action, const Vector2d& point,
                              const PointerInput& input, PointerPath path);

  /// Send the pointer event and the mouse event of an action, and move the focus after a press.
  /// @return False if a listener prevented a default action.
  bool sendActionEvents(PointerAction action, const PointerInput& input,
                        const PointerChange& change);

  /// Send the events that follow when a button was released, and add what was clicked to
  /// \p result.
  void sendEventsAfterRelease(const Vector2d& point, const PointerInput& input,
                              const PointerChange& change, PointerEventResult& result);

  /// Send `click` or `auxclick`, and `dblclick`, and add what was clicked to \p result.
  void sendClick(const PointerChange& change, const PointerInput& input,
                 PointerEventResult& result);

  /// Get the link that a click on a path activates, if any.
  std::optional<LinkHit> linkOfPath(const PointerPath& path,
                                    std::span<const SVGElement> instances) const;

  /// Read again where a link goes. Empty if it is no longer a link.
  std::optional<LinkHit> updateLink(std::optional<LinkHit> link) const;

  /// Move the focus to \p next, or take it away if empty, and send the events for it.
  void moveFocus(const std::optional<SVGElement>& next);

  /// Return whether the document takes input, which depends on its \ref ProcessingMode.
  bool acceptsInput() const;

  /// Return whether \ref focus can give the focus to an element now.
  bool canFocus(const SVGElement& element) const;

  class InputScope;

  SVGDocument document_;
  std::map<int, PointerState> pointers_;  ///< By \ref PointerInput::pointerId.
  std::optional<SVGElement> focused_;     ///< Can be an element that is no longer in the document.
  DomEvent::EndFlag input_;               ///< Exists while events for one input are sent.
};

}  // namespace donner::svg
