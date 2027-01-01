#pragma once
/// @file

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/Expected.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/core/Event.h"
#include "donner/svg/core/ProcessingMode.h"
#include "donner/svg/resources/FontCatalogTypes.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {

namespace components {
class DocumentResourceFamilyBudget;
}

class SVGDocument;
class SVGElement;
class SVGSVGElement;
class SVGDocumentMutation;

namespace internal {
/// Internal helper to project an XML element subtree into SVG components without pulling
/// source-editing projection symbols into `SVGDocument`'s constructor.
std::optional<ParseDiagnostic> ProjectXMLSubtree(SVGDocument& document, const xml::XMLNode& node,
                                                 bool contentsReparsed,
                                                 std::span<const xml::XMLSourceDelta> deltas = {},
                                                 bool withDescendants = true);

/// Upgrade installed SVG tree model hooks on \p registry to use narrowed live-style invalidation
/// for interactive source editing.
void UpgradeSvgTreeModelHooksForLiveEditing(Registry& registry);

/// Resynchronize document-prolog `<?xml-stylesheet?>` processing instructions on \p document.
void SyncPrologXmlStylesheets(SVGDocument& document);
}  // namespace internal

/// A declarative animation boundary observed over a time interval.
struct SVGAnimationEvent {
  /// Boundary kind.
  enum class Type {
    Begin,   ///< The animation's active interval began.
    Repeat,  ///< The animation started a new repeat iteration.
    End,     ///< The animation's active interval ended.
  };
  SVGElement animation;      ///< Animation element producing the boundary.
  Type type;                 ///< Boundary kind.
  double time;               ///< Document time in seconds.
  uint64_t repeatIndex = 0;  ///< One-based repeat index, zero for begin/end.
};

/// Bounded lifecycle query result. An incomplete query returns no partial events.
struct SVGAnimationEventBatch {
  std::vector<SVGAnimationEvent> events;  ///< Boundaries sorted by document time.
  bool complete = true;                   ///< False for invalid bounds or budget exhaustion.
};

/// Readiness of catalog-dependent geometry or pixels for an explicit element target.
struct FontResourcePreflight {
  /// Readiness or refusal category from font-resource preflight.
  enum class Status {
    Ready,          ///< Every known catalog dependency is resolved.
    PendingFonts,   ///< Bytes or decode admission are still pending.
    Unavailable,    ///< A known catalog face failed permanently for its current content.
    NeedsRender,    ///< Render preparation or lazy referenced content must run before retrying.
    InvalidTarget,  ///< The target is foreign, stale, or no longer attached to this document.
    ResourceLimit,  ///< A bounded dependency traversal or font resource limit was exceeded.
  };

  Status status = Status::NeedsRender;  //!< Current readiness of the target's font resources.
  std::vector<FontFaceDependency> dependencies;  ///< Full face identities and current states.
};

/// Write the font-preflight status type and numeric value for diagnostics.
/// @param os Output stream.
/// @param status Status value to format.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, FontResourcePreflight::Status status) {
  return os << "FontResourcePreflight::Status(" << static_cast<int>(status) << ")";
}

/**
 * Extension IRI a host declares with \ref SVGDocument::setSupportedExtensions when it supplies the
 * content of `foreignObject` elements, so `requiredExtensions` can select between that content and
 * a `<switch>` fallback.
 */
inline constexpr std::string_view kRenderTargetExtension =
    "https://donnersvg.com/extensions/RenderTarget";

/**
 * Represents a parsed SVG document containing a tree of \ref SVGElement nodes.
 *
 * To create a document, parse SVG content with \ref donner::svg::parser::SVGParser::ParseSVG, or
 * construct an empty document and build the tree programmatically. Access the root `<svg>` element
 * with svgElement(), find elements with querySelector(), and render with \ref
 * donner::svg::Renderer.
 *
 * SVGDocument and \ref SVGElement expose a familiar DOM API for traversal and manipulation (e.g.,
 * `firstChild()`, `appendChild()`, `querySelector()`). Elements are lightweight value types that
 * can be copied and passed on the stack.
 *
 * SVGDocument defaults to \ref donner::svg::ThreadingMode::SingleThreaded. To access the DOM from
 * multiple threads, opt into \ref donner::svg::ThreadingMode::ConcurrentDom and use the DOM facade
 * APIs or scoped access helpers. Direct ECS access through `registry()` and `entityHandle()` is
 * only conditionally safe while the caller holds an explicit document access guard.
 *
 * @note Internally, data is stored using an Entity Component System (ECS) for cache-friendly
 * access during rendering. The `registry()` and `entityHandle()` accessors expose this for
 * advanced use cases, but most users can ignore the ECS layer entirely.
 *
 * @see \ref SVGElement
 */
class SVGDocument {
public:
  struct Settings;

  /// Opaque, equality-comparable identity of the current resource-loading and parsing policy.
  class ResourcePolicySnapshot {
  public:
    /// Whether both snapshots identify the same resource-loading and parsing policy.
    bool operator==(const ResourcePolicySnapshot&) const = default;

  private:
    friend class SVGDocument;
    ResourcePolicySnapshot(std::uint64_t generation, std::shared_ptr<const void> familyIdentity,
                           std::size_t maximumPayloadBytes)
        : generation_(generation),
          familyIdentity_(std::move(familyIdentity)),
          maximumPayloadBytes_(maximumPayloadBytes) {}

    std::uint64_t generation_;
    std::shared_ptr<const void> familyIdentity_;
    std::size_t maximumPayloadBytes_;
  };

  /// Capture policy identity, or nullopt when the current resource policy is inconsistent.
  std::optional<ResourcePolicySnapshot> resourcePolicySnapshot() const;
  /// Callback used to parse external SVG content referenced from within a document.
  using SvgParseCallback = std::function<std::optional<SVGDocumentHandle>(
      const std::vector<uint8_t>& svgContent, ParseWarningSink& warningSink)>;

private:
  friend class SVGElement;
  friend class parser::SVGParserImpl;
  friend std::optional<ParseDiagnostic> internal::ProjectXMLSubtree(
      SVGDocument& document, const xml::XMLNode& node, bool contentsReparsed,
      std::span<const xml::XMLSourceDelta> deltas, bool withDescendants);
  friend void internal::UpgradeSvgTreeModelHooksForLiveEditing(Registry& registry);
  friend void internal::SyncPrologXmlStylesheets(SVGDocument& document);

  /// Internal constructor used by \ref SVGElement, to rehydrate a SVGDocument from shared state.
  explicit SVGDocument(SVGDocumentHandle documentState)
      : documentState_(std::move(documentState)) {}

  /**
   * Internal constructor used by the main SVGDocument constructor and \ref
   * donner::svg::parser::SVGParser.
   *
   * @param documentState Shared state for the document.
   * @param settings Settings to configure the document.
   * @param ontoEntityHandle Optional handle to an existing entity, used by SVGParser to create the
   * SVG on an existing XML tree.
   */
  explicit SVGDocument(SVGDocumentHandle documentState, Settings settings,
                       EntityHandle ontoEntityHandle);

public:
  /// Constructor to create an empty SVGDocument with default settings.
  SVGDocument();

  /**
   * Constructor to create an empty SVGDocument.
   *
   * To load a document from an SVG file, use \ref donner::svg::parser::SVGParser::ParseSVG.
   *
   * @param settings Settings to configure the document.
   */
  explicit SVGDocument(Settings settings);

  /**
   * Get the underlying ECS Registry, which holds all data for the document.
   *
   * This is an unsafe advanced escape hatch. In \ref donner::svg::ThreadingMode::ConcurrentDom,
   * callers must hold an explicit document access guard while reading or mutating the returned
   * registry.
   */
  Registry& unsafeRegistry() { return documentState_->registry(); }

  /**
   * Get the underlying ECS Registry, which holds all data for the document.
   *
   * This is an unsafe advanced escape hatch. In \ref donner::svg::ThreadingMode::ConcurrentDom,
   * callers must hold an explicit document access guard while reading the returned registry.
   */
  const Registry& unsafeRegistry() const { return documentState_->registry(); }

  /// Get the underlying ECS Registry, which holds all data for the document, for advanced use.
  Registry& registry() {
    assertScopedRegistryAccessAllowed();
    return unsafeRegistry();
  }
  /// Get the underlying ECS Registry, which holds all data for the document, for advanced use.
  const Registry& registry() const {
    assertScopedRegistryAccessAllowed();
    return unsafeRegistry();
  }
  /**
   * Get the internal shared document handle used by this value facade.
   *
   * @return Shared document-state handle backing this \ref SVGDocument.
   */
  SVGDocumentHandle handle() const { return documentState_; }

  /// Current DOM threading policy for this document.
  ThreadingMode threadingMode() const { return documentState_->threadingMode(); }

  /**
   * Set the DOM threading policy for this document.
   *
   * @param mode New threading mode.
   */
  void setThreadingMode(ThreadingMode mode) { documentState_->setThreadingMode(mode); }

  /// Acquire scoped read access to the underlying document state.
  DocumentReadAccess readAccess() const { return documentState_->read(); }

  /// Attempt to acquire scoped read access without waiting for a concurrent writer.
  std::optional<DocumentReadAccess> tryReadAccess() const {
    return DocumentReadAccess::tryAcquire(*documentState_);
  }

  /// Acquire scoped write access to the underlying document state.
  DocumentWriteAccess writeAccess() const { return documentState_->write(); }

  /// Try to acquire scoped write access without waiting.
  std::optional<DocumentWriteAccess> tryWriteAccess() const { return documentState_->tryWrite(); }

  /**
   * Run a callback with scoped read access to this document.
   *
   * In \ref donner::svg::ThreadingMode::ConcurrentDom, use this to batch repeated reads such as
   * traversal or selector scans under one document read lock.
   *
   * @param callback Callable invoked as `callback(DocumentReadAccess&)`.
   */
  template <typename Callback>
  decltype(auto) withReadAccess(Callback&& callback) const {
    DocumentReadAccess access = readAccess();
    using Result = std::invoke_result_t<Callback, DocumentReadAccess&>;
    if constexpr (std::is_void_v<Result>) {
      std::forward<Callback>(callback)(access);
    } else {
      return std::forward<Callback>(callback)(access);
    }
  }

  /**
   * Run a callback with scoped write access to this document.
   *
   * Nested DOM setters called by the callback reuse this write access and coalesce their mutation
   * revision bumps into one revision increment for the whole callback. If the callback also changes
   * another document, that one divides its budget for parsed values only at its next change.
   * Callbacks can accept either
   * \ref donner::svg::DocumentWriteAccess for raw ECS work or
   * \ref donner::svg::SVGDocumentMutation for typed DOM mutation
   * helpers.
   *
   * @param callback Callable invoked as `callback(DocumentWriteAccess&)` or
   * `callback(SVGDocumentMutation&)`.
   */
  template <typename Callback>
  decltype(auto) withWriteAccess(Callback&& callback) const;

  /**
   * Rehydrate an \ref SVGDocument facade from an internal shared document handle.
   *
   * @param handle Shared document-state handle to wrap.
   * @return A new \ref SVGDocument facade referencing the same underlying document state.
   */
  static SVGDocument CreateFromHandle(SVGDocumentHandle handle) {
    return SVGDocument(std::move(handle));
  }

  /**
   * Return true when the document carries render invalidation that the renderer has not yet
   * consumed: per-entity dirty flags, a queued full render-tree rebuild / style recompute, a
   * queued rebuild of the rendering instances alone, or changes already prepared by a non-drawing
   * query (such as hit testing) that no draw has consumed yet.
   * Always false before the render tree has been built for the first time.
   *
   * UI surfaces that prepare the document for auxiliary rendering (for example the editor's
   * layer-thumbnail refresh) use this to avoid consuming pending invalidation ahead of the
   * canvas renderer.
   */
  bool hasPendingRenderInvalidation() const;

  /// Adopt newly available fonts and invalidate affected geometry/paint without changing source.
  /// Call only at a frame boundary, before rendering begins. Returns whether rendering changed.
  bool refreshFontResources();

  /// Resolution revision owned by this document's font manager, independent of XML source edits.
  uint64_t fontResourceRevision() const;

  /// True when font dependency tracking exceeded the document's configured resource budget.
  /// Output operations must fail instead of treating an incomplete dependency list as ready.
  bool fontResourcesExceeded() const;
  /// Cheap readiness query for frame scheduling; does not traverse the render graph.
  bool hasUnresolvedFontResources() const;

  /// Current font dependencies used by the prepared render tree. Unresolved metrics cannot prove
  /// a root is outside the viewport, so these represent conservative visible-document demand.
  /// Unused definitions and catalog enumeration do not create dependencies here.
  FontResourcePreflight renderedFontResources() const;

  /// Dependency-only compatibility view; an empty result does not establish readiness.
  std::vector<FontFaceDependency> renderedFontDependencies() const;

  /// Current dependency values for an element and its prepared rendering references.
  /// An empty list does not establish output readiness; use preflightFontResourcesForElement.
  std::vector<FontFaceDependency> fontDependenciesForElement(const SVGElement& element) const;

  /// Prepare a target's text and follow its actual rendering references without changing source.
  /// Pending canvas invalidation is preserved and returns NeedsRender; lazy fragment images also
  /// require a render before readiness can be established. Does not request network bytes.
  FontResourcePreflight preflightFontResourcesForElement(const SVGElement& element);

  /// Return the number of SVG element entities currently owned by the document.
  std::size_t elementCount() const;

  /// Count the elements, texts, comments and processing instructions that the document owns,
  /// including those that were removed and that something still refers to.
  std::size_t nodeCount() const;

  /// Size of what the author wrote. See \ref contentSize.
  struct ContentSize {
    std::size_t attributes = 0;  ///< Number of attributes.
    std::size_t bytes = 0;       ///< Length of the names of elements, all attributes and all texts.
  };

  /// Measure the nodes that \ref nodeCount counts.
  ContentSize contentSize() const;

  /// Number of levels of elements that a document can have when its source text is parsed. A
  /// document with a \ref source::SourceView cannot get more levels. Without one, \ref
  /// SVGElement::insertBefore and the functions like it do not check the number.
  std::size_t maximumTreeDepth() const;

  /**
   * Rehydrate the underlying XML document facade over this SVG document's shared registry.
   */
  xml::XMLDocument xmlDocument() const;

  /**
   * Set an element attribute and project it into SVG semantics.
   *
   * @param element Element whose attribute should be set.
   * @param name Attribute name to set.
   * @param value Raw unescaped attribute value.
   */
  xml::ApplySourceEditResult setElementAttribute(const SVGElement& element,
                                                 const xml::XMLQualifiedNameRef& name,
                                                 std::string_view value);

  /**
   * Remove an element attribute and return any XML-owned source edit result.
   *
   * Element-specific typed state is reset on programmatic documents as well as source-backed
   * documents.
   *
   * @param element Element whose attribute should be removed.
   * @param name Attribute name to remove.
   */
  xml::ApplySourceEditResult removeElementAttribute(const SVGElement& element,
                                                    const xml::XMLQualifiedNameRef& name);

  /**
   * Insert an element into the document tree. A \ref source::SourceView of the document gets the
   * text of the element in the same change.
   *
   * SVG elements stay in the SVG namespace, also where their prefix has another meaning. An element
   * that is new in the document can get another prefix, as \ref SVGElement::CreateElement
   * describes. An element that moves within the document keeps its names and gets the `xmlns`
   * attributes that the names of SVG elements in it need. Prefixes that only other names use, such
   * as that of an `xlink:href` attribute, must be declared at the new place. An element without a
   * prefix whose own `xmlns` attribute names another namespace leaves the SVG namespace if no
   * prefix there means it.
   *
   * An element without a prefix that is outside of the SVG namespace stays outside if it is new in
   * the document.
   *
   * @param parent Element that receives \p element as a child.
   * @param element Element to insert.
   * @param referenceElement Optional existing child to insert before.
   */
  xml::ApplySourceEditResult insertElement(
      const SVGElement& parent, const SVGElement& element,
      std::optional<SVGElement> referenceElement = std::nullopt);

  /**
   * Remove an element from the document tree and return any XML-owned source edit result.
   *
   * The root \ref svgElement cannot be removed: the result is unapplied and carries a diagnostic,
   * and the document and its source are unchanged. For an element that is not in the source, the
   * result is unapplied without a diagnostic, but the element is removed.
   *
   * @param element Element to remove.
   */
  xml::ApplySourceEditResult removeElement(const SVGElement& element);

  /**
   * Remove multiple elements from the document tree.
   *
   * @param elements Elements to remove.
   */
  xml::ApplySourceEditResult removeElements(std::span<const SVGElement> elements);

  /**
   * Replace an element's text content and update typed state.
   *
   * @param element Element whose text content to replace.
   * @param text New text content (raw, unescaped). An empty string clears the content.
   */
  xml::ApplySourceEditResult setElementTextContent(const SVGElement& element,
                                                   std::string_view text);

  /// Get the root ECS Entity of the document, for advanced use.
  EntityHandle rootEntityHandle() const;

  /// Get the root \ref xml_svg element of the document.
  SVGSVGElement svgElement() const;

  /**
   * Get the element that has the focus, or the root element if none has it, as the DOM's
   * `activeElement` does. To tell the two apart, use
   * \ref donner::svg::DonnerController::focusedElement.
   *
   * An element keeps the focus if it is hidden later, or loses its `tabindex` or `href`. Browsers
   * take the focus away at the next draw.
   */
  SVGElement activeElement() const;

  /**
   * Set the canvas (output image) size to a fixed width and height, in pixels.
   *
   * This controls the rendered output dimensions and may differ from the SVG's viewBox. The
   * document is scaled uniformly to fit within this size, so \ref canvasSize may be smaller than
   * the requested size in one dimension. If not set (or after \ref useAutomaticCanvasSize), the
   * size comes from the root `<svg>` element's `width`, `height`, and `viewBox`, falling back to
   * 512x512.
   *
   * The requested size is also the viewport of CSS media features such as `width` and
   * `orientation`. Without one that viewport is 512x512, whatever the size of the root element,
   * since stylesheets can change that size.
   *
   * @param width Width of the canvas, in pixels. Must be positive.
   * @param height Height of the canvas, in pixels. Must be positive.
   */
  void setCanvasSize(int width, int height);

  /**
   * Set the current document time for animations, in seconds from the document start.
   *
   * Advancing the document time causes the animation system to update animated attribute values
   * on the next render. Declarative animations invalidate the render tree; animated raster images
   * mark only their content frame when their displayed frame changes. Non-finite values are
   * ignored.
   *
   * Donner has no animation clock of its own: the host supplies every sample time, typically from
   * its frame clock. Any finite time is accepted, including an earlier one; seeking backward
   * samples the intervals that already exist at that time rather than restarting animations. Use
   * \ref restartAnimations to replay from time zero. Documents parsed with
   * \ref donner::svg::ProcessingMode::SecureStatic keep their clock but never apply animated
   * values.
   *
   * If the document runs scripts, this also runs their timers and animation frames that waited for
   * the time, each at most once. They can change the document. With
   * \ref donner::svg::ThreadingMode::ConcurrentDom, they do not run while the thread holds access
   * to the document, and \ref takeScriptDiagnostics reports that.
   *
   * @param seconds Document time in seconds.
   */
  void setTime(double seconds);

  /**
   * Return the document time for which the next timer or animation frame of the document's scripts
   * waits, so that an application can call \ref setTime then. The current time, or an earlier one,
   * means that a script wants to run again with the next frame.
   *
   * The same rule for access to the document applies as for \ref setTime.
   *
   * @return Document time in seconds. Empty if no script waits.
   */
  std::optional<double> nextScriptTime();

  /**
   * Return the errors of the document's scripts since the last call, oldest first. Errors during
   * parsing go to the \ref donner::ParseWarningSink instead. At most 100 errors are kept.
   *
   * A script controls the text of its exceptions, so do not trust it.
   */
  std::vector<ParseDiagnostic> takeScriptDiagnostics();

  /**
   * Get the current document time in seconds.
   */
  double currentTime() const;

  /**
   * Start a fresh animation session at time zero, including animations with restart="never".
   * Preserves the authored document and element identity. The next render evaluates time zero.
   */
  void restartAnimations();

  /**
   * Call a function when an event with the name \p type reaches the document. Works like the DOM's
   * `addEventListener`, but a function that is added twice is called twice.
   *
   * The document owns the function until the listener is removed. A handle to an
   * element or to the document that the function keeps therefore keeps the document in memory; use
   * \ref DomEvent::currentTarget and \ref DomEvent::target instead. The function can be destroyed
   * while the document is changing, so the destructors of what it keeps must not use the document.
   * Releasing handles is safe.
   *
   * @param type Name of the event, such as `click`, or any other name that the application sends.
   * @param callback Function to call. It can change the document. With
   * \ref donner::svg::ThreadingMode::ConcurrentDom, it runs on the thread that sends the event.
   * @param options When and how to call it.
   * @return Identifies the listener for \ref removeEventListener. Empty if \p callback is empty,
   * which adds nothing.
   */
  ListenerHandle addEventListener(std::string_view type, EventCallback callback,
                                  const EventListenerOptions& options = {});

  /**
   * Remove an event listener. If this thread is sending its event, the listener is not called any
   * more. Another thread that is sending it can still be in the listener, or just about to call it.
   *
   * @param listener Result of \ref addEventListener.
   * @return False if the document does not have this listener.
   */
  bool removeEventListener(ListenerHandle listener);

  /**
   * Send an event to the document itself, for example `load`. Its target is empty. To send an event
   * to an element, use \ref donner::svg::SVGElement::dispatchEvent.
   *
   * @pre In \ref donner::svg::ThreadingMode::ConcurrentDom, this thread does not hold access to the
   * document.
   *
   * @param event Event to send. It can be sent again afterwards.
   * @return The same as \ref donner::svg::SVGElement::dispatchEvent.
   */
  Expected<bool, DomError> dispatchEvent(DomEvent& event) const;

  /**
   * Deliver a mouse event to declarative SVG animation begin/end triggers.
   * Supports event names such as `click` and `mouseover`, optionally prefixed by an element ID
   * (`button.click`). Bubbling events also reach ancestors. Does not execute scripts or edit
   * source. Secure documents ignore interactive events.
   * @param type Event being delivered.
   * @param target Element under the pointer, belonging to this document.
   * @param instancePath Authored nodes on the hit's shadow path, as captured by DonnerController.
   * @return True if an animation interval changed; false for ignored events or invalid targets.
   */
  bool dispatchMouseEvent(EventType type, const SVGElement& target,
                          std::span<const SVGElement> instancePath = {});

  /** Deliver a named host event to declarative timing, without executing scripts.
   * @param name Event name, at most 128 bytes.
   * @param target Attached target belonging to this document.
   * @param bubbles Whether the event also reaches ancestors.
   * @param instancePath Authored nodes on the hit's shadow path, as captured by DonnerController.
   * @return Whether a runtime timing instance was retained; secure documents reject events.
   */
  bool dispatchAnimationEvent(std::string_view name, const SVGElement& target, bool bubbles = true,
                              std::span<const SVGElement> instancePath = {});

  /** Schedule a begin instance for an attached animation element. An end that was scheduled for the
   * same time before, and ended no interval, does not apply to the new one.
   * @param animation Animation element in this document.
   * @param offset Seconds relative to the current document time, including negative offsets.
   * @return Whether a runtime instance was retained. Secure documents reject host control.
   */
  bool beginAnimation(const SVGElement& animation, double offset = 0);

  /** Schedule an end instance for an attached animation element, which need not be active. It ends
   * the interval that is active at that time. If an animation has no interval because all its ends
   * are before its begin, a later end can create one.
   * @param animation Animation element in this document.
   * @param offset Seconds relative to the current document time.
   * @return Whether a runtime instance was retained. Secure documents reject host control.
   */
  bool endAnimation(const SVGElement& animation, double offset = 0);

  /** Query animation lifecycle boundaries in the half-open interval (from, to].
   * Events are returned as values; no callback runs under document access. The query does not
   * change the document clock. Queries exceeding 4096 boundaries return an incomplete empty batch.
   * @param from Exclusive start time, finite.
   * @param to Inclusive end time, finite and not less than from.
   * @return Chronological lifecycle boundaries, or an incomplete batch when bounded out.
   */
  SVGAnimationEventBatch animationEvents(double from, double to);

  /**
   * Automatically determine the canvas size from the root `<svg>` element's `width`, `height`,
   * and `viewBox`. If those do not define a size, falls back to the default size (512x512).
   */
  void useAutomaticCanvasSize();

  /**
   * Set the media type, color scheme and resolution that CSS media queries are evaluated against,
   * in `@media` and `@import` rules and the `media` attribute of \ref xml_style. Images and
   * external documents that this document draws use the same settings.
   *
   * If the settings differ from the current ones, the document is restyled and drawn again on the
   * next render, without being parsed again.
   *
   * @param settings Media settings. A resolution that is not greater than zero, or is NaN, is
   *   replaced by the default, 1.
   */
  void setMediaSettings(const css::MediaSettings& settings);

  /// Get the URL that the document was loaded from, without a fragment, or an empty string if it
  /// has none. This is \ref Settings::documentUrl with percent-encoding and without dot segments.
  RcString documentUrl() const;

  /// Get the settings that CSS media queries are evaluated against.
  css::MediaSettings mediaSettings() const;

  /**
   * Get the size of the rendered output, in pixels.
   *
   * Without an explicit canvas size, this is the document size from the root `<svg>` element's
   * `width`, `height`, and `viewBox`, or 512x512 if those do not define a size. With a size from
   * \ref setCanvasSize, this is the document size scaled uniformly to fit within it.
   */
  Vector2i canvasSize() const;

  /**
   * Return the exact bounds requested by setCanvasSize(), or nullopt for automatic sizing.
   * Unlike canvasSize(), this value is not reduced to fit the document's aspect ratio.
   */
  std::optional<Vector2i> canvasSizeOverride() const;

  /**
   * Get the width of the SVG document, in pixels.
   *
   * This is the width of the canvas, which may be different from the width of the SVG content.
   */
  int width() const { return canvasSize().x; }

  /**
   * Get the height of the SVG document, in pixels.
   *
   * This is the height of the canvas, which may be different from the height of the SVG content.
   */
  int height() const { return canvasSize().y; }

  /**
   * Returns the transform that maps points from the SVG document's viewBox
   * coordinate space into the canvas-scaled output space. This bakes in the
   * `preserveAspectRatio` fit (scale plus alignment offset) between the
   * viewBox and the current canvas size, the `transform` of the root \ref xml_svg, and its
   * \ref SVGSVGElement::currentScale and \ref SVGSVGElement::currentTranslate.
   *
   * Naming: per the `destFromSource` convention, applying this transform to
   * a viewBox-space point yields a canvas-space point - i.e. it is
   * `canvasFromDocument`. Callers that need the opposite direction (canvas
   * pixel to document viewBox coordinate, e.g. click math in editors and
   * viewers) should invert it.
   */
  Transform2d canvasFromDocumentTransform() const;

  /**
   * Display the document through one of its \ref xml_view elements, as a URL with a fragment such
   * as `file.svg#left` does. The `viewBox` and `preserveAspectRatio` that the view specifies
   * replace those of the root `<svg>` for rendering, hit testing and coordinate queries. The root's
   * attributes, as returned by \ref SVGSVGElement::viewBox, do not change.
   *
   * The ID is resolved whenever the document is laid out, so adding, editing, renaming or removing
   * the view takes effect without calling this again. While the ID names no `<view>`, the
   * document's own view is displayed.
   *
   * @see https://www.w3.org/TR/SVG2/linking.html#SVGFragmentIdentifiers
   *
   * @param id ID of the view, without the `#` and percent-decoded. Empty selects the document's own
   *   view.
   */
  void setCurrentView(std::string_view id);

  /// Display the document's own view, undoing \ref setCurrentView.
  void clearCurrentView() { setCurrentView(std::string_view()); }

  /// Get the ID passed to \ref setCurrentView, or an empty string if none is selected. The ID may
  /// name no `<view>`.
  RcString currentView() const;

  /**
   * Set the user's preferred languages, in priority order, used to evaluate the `systemLanguage`
   * conditional processing attribute (on \ref xml_switch children and on renderable elements).
   *
   * Each entry is a BCP 47 language tag such as `"en"` or `"en-US"`. A `systemLanguage` value
   * matches when it equals (case-insensitive) one of these languages, or begins with one of these
   * languages followed by `-` (e.g. user language `"en"` matches `systemLanguage="en-GB"`).
   * `<switch>` selects the child matching the earliest entry in this list; other elements render
   * when any entry matches.
   *
   * Defaults to `{"en"}` when not set. Passing an empty list disables all `systemLanguage` matches.
   *
   * @param languages User's preferred languages, in priority order.
   */
  void setUserLanguages(std::vector<RcString> languages);

  /**
   * Get the user's preferred languages used to evaluate the `systemLanguage` conditional processing
   * attribute. Defaults to `{"en"}`.
   */
  std::vector<RcString> userLanguages() const;

  /**
   * Declare the extension IRIs this host supports, used to evaluate the `requiredExtensions`
   * conditional processing attribute (on \ref xml_switch children and on renderable elements).
   *
   * A present `requiredExtensions` value evaluates to true when it contains at least one
   * whitespace-separated IRI and every IRI equals, byte for byte, a declared IRI; an empty or
   * whitespace-only value evaluates to false per SVG 2 section 5.6.4, while an absent attribute
   * evaluates to true. Donner declares no extension itself, so by default any present value
   * evaluates to false. Declare \ref kRenderTargetExtension only when the host binds content to
   * `foreignObject` elements.
   *
   * Changing the set rebuilds the render tree, as \ref setUserLanguages does, without reparsing
   * the document. The set belongs to this document only: SVG sub-documents loaded through
   * `<image>` do not see it.
   *
   * @param extensions Supported extension IRIs. Duplicates are ignored, and entries that are empty
   *   or contain whitespace are dropped, since no token can equal them.
   */
  void setSupportedExtensions(std::vector<RcString> extensions);

  /**
   * Get the declared extension IRIs, sorted and without duplicates. Empty by default.
   */
  std::vector<RcString> supportedExtensions() const;

  /**
   * Returns true if the two SVGDocument handles reference the same underlying document.
   */
  bool operator==(const SVGDocument& other) const;

  /**
   * Find the first descendant of the root `<svg>` element, in document order, that matches the
   * given CSS selector. The root element itself is not matched; use \ref svgElement for it.
   *
   * This method performs its own scoped read. For repeated DOM reads in
   * \ref donner::svg::ThreadingMode::ConcurrentDom, wrap the whole scan in \ref withReadAccess so
   * nested reads reuse the same document access.
   *
   * ```
   * auto element = document.querySelector("#elementId");
   * ```
   *
   * Complex selectors are supported:
   * ```
   * auto element = document.querySelector("svg > g:nth-child(2) > rect");
   * ```
   *
   * @param selector CSS selector to match.
   * @return The first matching element, or `std::nullopt` if no element matches or the selector is
   * invalid. Use \ref tryQuerySelector to tell the two apart.
   */

  std::optional<SVGElement> querySelector(std::string_view selector);

  /**
   * Like \ref querySelector, but reports an invalid selector as an error, as the DOM does.
   *
   * @param selector CSS selector to match.
   * @return The first matching element or `std::nullopt`, `SyntaxError` if the selector is
   *   invalid, or `OperationError` if the search exceeds the selector work budget.
   */
  Expected<std::optional<SVGElement>, DomError> tryQuerySelector(std::string_view selector);

  /**
   * Find every descendant of the root `<svg>` element that matches the given CSS selector, in
   * document order. Like \ref querySelector, the root element itself is not matched, and `:scope`
   * refers to the root `<svg>` element, so `":scope > g"` finds its `g` children. Elements inside
   * `<use>` shadow trees are never returned.
   *
   * ```
   * for (SVGElement rect : document.querySelectorAll("g.layer rect")) { ... }
   * ```
   *
   * @param selector CSS selector to match.
   * @return The matching elements in document order. Empty if no element matches, if the selector
   * is invalid (no error is reported, matching \ref querySelector), or if the search exceeds the
   * selector work budget. Use \ref tryQuerySelectorAll to get the error.
   */
  std::vector<SVGElement> querySelectorAll(std::string_view selector);

  /**
   * Like \ref querySelectorAll, but reports an invalid selector as an error, as the DOM does.
   *
   * @param selector CSS selector to match.
   * @return The matching elements in document order, `SyntaxError` if the selector is
   *   invalid, or `OperationError` if the search exceeds the selector work budget.
   */
  Expected<std::vector<SVGElement>, DomError> tryQuerySelectorAll(std::string_view selector);

  /**
   * Find the first element in document order, including the root `<svg>` element, whose `id` is
   * exactly \p id. When several elements share an id, the first one in document order is
   * returned. Elements inside `<use>` shadow trees are never returned.
   *
   * Unlike `querySelector("#" + id)`, \p id is compared literally, so ids containing characters
   * that are special in CSS (such as `a.b`) need no escaping. This visits elements in document
   * order until the first match.
   *
   * @param id Element id to find. An empty id matches nothing.
   * @return The first element with that id, or `std::nullopt` if none exists.
   */
  std::optional<SVGElement> getElementById(std::string_view id) const;

  /// Find the target of a same-document reference such as "#section".
  std::optional<SVGElement> resolveFragment(const RcString& href) const;

private:
  friend class DomEvent;

  /**
   * Give an event to the declarative animations that wait for it at one of the given elements. An
   * ID in a timing value stands for the element that has it when this is called.
   *
   * @param name Event name. Nothing waits for a name of more than 128 bytes.
   * @param path Elements of this document, found before the listeners ran.
   */
  void dispatchAnimationEventToPath(std::string_view name, std::span<const SVGElement> path);

  /// Set the time for everything but scripts. See \ref setTime.
  void setAnimationTime(double seconds);

  bool scheduleAnimationBoundary(const SVGElement& animation, double offset, bool begin);
  /**
   * Apply every XML mutation in \p result to this SVG document's semantic projection, keeping the
   * first diagnostic.
   *
   * @param result XML edit result whose mutations to apply.
   */
  xml::ApplySourceEditResult setElementAttributeImpl(const SVGElement& element,
                                                     const xml::XMLQualifiedNameRef& name,
                                                     std::string_view value,
                                                     bool markSettledTransformPaint);

  /**
   * Parse the text of a `<title>`, `<desc>` or `<metadata>` element again, through the parser that
   * built this document, so its current text replaces the old. Does nothing for other elements.
   *
   * @param node XML element whose text changed.
   * @return An error, with the old text kept, if the new text exceeds the document's
   *   content-projection budget.
   */
  std::optional<ParseDiagnostic> reparseDescriptiveText(const xml::XMLNode& node);

  /**
   * Set an attribute of a projected element, and give the element the state that parsing the same
   * markup would.
   *
   * @param element Element to change.
   * @param name Attribute name.
   * @param value New attribute value.
   * @param reportTypedDiagnostic Whether to return a diagnostic that only the element-specific
   *   attribute parser gives. A projection leaves it out, since a diagnostic stops the projection.
   * @return The attribute's parse error or warning, if any.
   */
  std::optional<ParseDiagnostic> setAttributeLikeParse(SVGElement& element,
                                                       const xml::XMLQualifiedNameRef& name,
                                                       std::string_view value,
                                                       bool reportTypedDiagnostic = true,
                                                       bool markSettledTransformPaint = true);

  /**
   * Apply \p node's attributes to its projected SVG element. An attribute that cannot be parsed
   * does not affect the others.
   *
   * @param node XML element whose attributes to apply.
   * @param builtTypedElement Whether the projection just built the element's type, so it also needs
   *   the parser's type-specific attribute and content parsing.
   * @return The first error.
   */
  std::optional<ParseDiagnostic> projectXMLAttributes(const xml::XMLNode& node,
                                                      bool builtTypedElement);

  /**
   * Project an XML element subtree into SVG semantic components.
   *
   * Used after XML-owned element-subtree reparsing has already updated the DOM tree in place.
   * Existing SVG entities keep their identity. Newly cloned XML element nodes, and unknown elements
   * whose tag now names an SVG element type, are built as the parser builds them.
   *
   * @param node XML element subtree root.
   * @param contentsReparsed Whether a subtree reparse just synced the subtree from source, so an
   *   existing `<title>`, `<desc>` or `<metadata>` element in it parses its text again.
   * @param deltas The edit of the source, to parse only the edited rules of a stylesheet again.
   * @param withDescendants Whether to go into the child elements of \p node, or of the root
   *   element if \p node is the document.
   */
  std::optional<ParseDiagnostic> projectXMLSubtree(const xml::XMLNode& node, bool contentsReparsed,
                                                   std::span<const xml::XMLSourceDelta> deltas = {},
                                                   bool withDescendants = true);
  static void ensureTreeModelHooks(Registry& registry);
  static void upgradeTreeModelHooksForLiveEditing(Registry& registry);

  /**
   * Divide the budget for parsed values among the attributes and the contents of the elements in
   * document order, as a parse does. Contents are texts and style sheets. The text of a `<style>`
   * with another type than CSS gets no bytes. This runs at the end of each change, see \ref
   * DocumentState::setFinishChange, if the reserved bytes changed and an element has no room for
   * its attributes or its contents.
   *
   * Removed elements that are not destroyed yet and style properties with many values keep the
   * bytes that they have and take no part in this. If they fill most of the budget, other elements
   * can have room than after a parse of the same document.
   *
   * @param registry Registry of the document.
   */
  static void divideParsedPayloadBudget(Registry& registry);

  /**
   * Make a change directly on the XML tree, and build the SVG elements that it adds.
   *
   * @param change Makes the change.
   * @param insertedNode Root entity of an inserted subtree, or an invalid handle.
   */
  void applyDirectXMLChange(const std::function<void()>& change, EntityHandle insertedNode);

  /**
   * Build the SVG elements for the XML elements at and below \p handle that have none, as the
   * parser builds them. An element that has one only updates its reference, since the prefix
   * of an `href` can mean something else at the new place. Does nothing for a node outside the root
   * `<svg>`, since the namespace of an element can depend on its ancestors. Builds no elements
   * deeper than the document's limit for source edits, since drawing recurses into each level.
   *
   * @param handle Entity of the inserted node.
   */
  void buildInsertedXMLElements(EntityHandle handle);

  /**
   * Build the SVG element for one XML element, without its child elements. An attribute or text
   * that cannot be parsed, or that a resource limit refuses, is left out. This does not use the
   * functions that apply source edits, because programs that never edit a document also link it.
   *
   * @param node XML element without an SVG element.
   */
  void buildXMLElement(const xml::XMLNode& node);

  std::optional<ParseDiagnostic> projectXMLNodeTextAndStyle(
      EntityHandle handle, const xml::XMLNode& node, bool builtTypedElement, bool contentsReparsed,
      std::span<const xml::XMLSourceDelta> deltas);
  /// Project the subtree while the caller handles selector authority on a rejected projection.
  /// @param node XML element subtree root.
  /// @param contentsReparsed Whether authored contents were replaced from source.
  std::optional<ParseDiagnostic> projectXMLSubtreeContents(
      const xml::XMLNode& node, bool contentsReparsed,
      std::span<const xml::XMLSourceDelta> deltas = {}, bool withDescendants = true);
  std::optional<ParseDiagnostic> projectXMLChildren(
      const xml::XMLNode& node, bool contentsReparsed,
      std::span<const xml::XMLSourceDelta> deltas = {});
  std::optional<ParseDiagnostic> reprojectAttributesNonIncremental(const xml::XMLNode& node,
                                                                   bool builtTypedElement);
  /// Project one XML element, and set \p firstDiagnostic to its first diagnostic if there is none.
  /// @return Whether its children have to be projected too.
  bool reprojectXMLElementNonIncremental(const xml::XMLNode& node, bool contentsReparsed,
                                         std::optional<ParseDiagnostic>& firstDiagnostic);
  std::optional<ParseDiagnostic> reprojectXMLSubtreeNonIncremental(const xml::XMLNode& node,
                                                                   bool contentsReparsed);
  void reconcileNamespaceMutation(const xml::XMLNode& node, const xml::XMLQualifiedNameRef& name);

  void assertScopedRegistryAccessAllowed() const {
    UTILS_RELEASE_ASSERT_MSG(
        documentState_->threadingMode() != ThreadingMode::ConcurrentDom ||
            documentState_->currentThreadHasAccess(),
        "SVGDocument::registry() requires withReadAccess() or withWriteAccess() in "
        "ConcurrentDom; use unsafeRegistry() for intentionally unguarded ECS access");
  }

  /// Shared state containing the loaded document registry and mutation bookkeeping.
  SVGDocumentHandle documentState_;
};

/// Typed DOM mutation helper used by \ref SVGDocument::withWriteAccess.
class SVGDocumentMutation {
public:
  /**
   * Create a mutation helper over an active document write access.
   *
   * @param document Document facade being mutated.
   * @param access Active write access for the document.
   */
  explicit SVGDocumentMutation(SVGDocument document, DocumentWriteAccess& access);

  /// Copying mutation helpers is not allowed.
  SVGDocumentMutation(const SVGDocumentMutation& other) = delete;

  /// Moving mutation helpers is not allowed.
  SVGDocumentMutation(SVGDocumentMutation&& other) noexcept = delete;

  /// Copying mutation helpers is not allowed.
  SVGDocumentMutation& operator=(const SVGDocumentMutation& other) = delete;

  /// Moving mutation helpers is not allowed.
  SVGDocumentMutation& operator=(SVGDocumentMutation&& other) noexcept = delete;

  /// Get the raw write access for advanced ECS mutation.
  DocumentWriteAccess& access() const;

  /**
   * Set the canvas size.
   *
   * @param width Width of the canvas, in pixels.
   * @param height Height of the canvas, in pixels.
   */
  void setCanvasSize(int width, int height);

  /// Automatically determine the canvas size from the root `<svg>` element.
  void useAutomaticCanvasSize();

  /**
   * Set an element attribute.
   *
   * @param element Element to mutate.
   * @param name Attribute name.
   * @param value Attribute value.
   * @return The result of \ref SVGElement::setAttribute.
   */
  Expected<void, DomError> setAttribute(SVGElement element, const xml::XMLQualifiedNameRef& name,
                                        std::string_view value);

  /**
   * Remove an element attribute.
   *
   * @param element Element to mutate.
   * @param name Attribute name.
   */
  void removeAttribute(SVGElement element, const xml::XMLQualifiedNameRef& name);

  /**
   * Insert \p newNode into \p parent before \p referenceNode.
   *
   * @param parent Parent element to mutate.
   * @param newNode Node to insert.
   * @param referenceNode Existing child to insert before, or \c std::nullopt.
   */
  Expected<void, DomError> insertBefore(SVGElement parent, const SVGElement& newNode,
                                        std::optional<SVGElement> referenceNode);

  /**
   * Append \p child to \p parent.
   *
   * @param parent Parent element to mutate.
   * @param child Child to append.
   */
  Expected<void, DomError> appendChild(SVGElement parent, const SVGElement& child);

  /**
   * Replace \p oldChild with \p newChild under \p parent.
   *
   * @param parent Parent element to mutate.
   * @param newChild Child to insert.
   * @param oldChild Existing child to remove.
   */
  Expected<void, DomError> replaceChild(SVGElement parent, const SVGElement& newChild,
                                        const SVGElement& oldChild);

  /**
   * Remove \p child from \p parent.
   *
   * @param parent Parent element to mutate.
   * @param child Child to remove.
   */
  Expected<void, DomError> removeChild(SVGElement parent, const SVGElement& child);

  /**
   * Remove \p element from its parent, if it has one.
   *
   * @param element Element to remove.
   */
  void remove(SVGElement element);

private:
  SVGDocument document_;
  DocumentWriteAccess* access_;
};

template <typename Callback>
decltype(auto) SVGDocument::withWriteAccess(Callback&& callback) const {
  DocumentMutationBatch batch(*documentState_);
  if constexpr (std::is_invocable_v<Callback, DocumentWriteAccess&>) {
    using Result = std::invoke_result_t<Callback, DocumentWriteAccess&>;
    if constexpr (std::is_void_v<Result>) {
      std::forward<Callback>(callback)(batch.access());
    } else {
      return std::forward<Callback>(callback)(batch.access());
    }
  } else {
    SVGDocumentMutation mutation(SVGDocument::CreateFromHandle(documentState_), batch.access());
    using Result = std::invoke_result_t<Callback, SVGDocumentMutation&>;
    if constexpr (std::is_void_v<Result>) {
      std::forward<Callback>(callback)(mutation);
    } else {
      return std::forward<Callback>(callback)(mutation);
    }
  }
}

/// Document settings which configure the document behavior.
struct SVGDocument::Settings {
  /// Resource loader to use for loading external resources.
  std::unique_ptr<ResourceLoaderInterface> resourceLoader;

  /// Processing mode for this document. Defaults to \ref
  /// donner::svg::ProcessingMode::DynamicInteractive.
  ProcessingMode processingMode = ProcessingMode::DynamicInteractive;

  /**
   * Callback to parse SVG content into sub-documents.
   *
   * It should not draw the document that it loads for.
   *
   * It may return a document that other documents already use. Documents must not refer to each
   * other in a circle, directly or through others. A thread that draws a document, or refreshes its
   * fonts, keeps the access of that document while it waits for the access of the documents in it,
   * so threads that use documents of such a circle can wait for each other forever.
   *
   * The application can keep a document that the callback returned, and edit it later. Such an edit
   * is only sure to be drawn after something in this document changed too.
   *
   * Images do not run scripts, so \ref donner::svg::parser::SVGParser runs none while it is called
   * from this callback. A callback that parses on another thread must set
   * `SVGParser::Options::runScripts` to false.
   *
   * In \ref ThreadingMode::ConcurrentDom, a draw calls this without access to the document, so it
   * may wait for other threads that use the document, and several threads that draw can call it at
   * the same time. The documents that it returns have to use the same mode. Do not make such a
   * document refer to more files while another thread can draw it.
   *
   * The program stops if an SVG file that is not loaded yet is needed while a thread already holds
   * access, or for a bounding box or a hit test. Draw the document once before. A `fill` or
   * `stroke` that needs such a file uses its fallback instead.
   */
  SvgParseCallback svgParseCallback;

  /// Shared live-memory envelope for this document and parsed external SVG subdocuments.
  std::shared_ptr<components::DocumentResourceFamilyBudget> resourceFamilyBudget;

  /// Optional override for the root `<svg>` user-agent stylesheet; empty uses the default SVG2
  /// user-agent stylesheet.
  RcString userAgentStylesheet;

  /**
   * URL that this document was loaded from, such as `https://example.com/icons/drawing.svg`, or
   * empty when it has none.
   *
   * A reference that equals this URL, apart from its fragment, names this document: in
   * `drawing.svg`, `drawing.svg#a` is the same as `#a`. Without a document URL only `#a` is.
   *
   * The URL is only compared with references. It grants no access, and \ref resourceLoader still
   * receives references as they were authored.
   *
   * SVG files that this document loads get their own URL from it, except those that a custom
   * \ref svgParseCallback parses.
   *
   * For a local file, percent-encode a `%`, `?` or `#` in its path. The URL may be relative, such
   * as `drawing.svg`; its absolute form is then the URL of another document.
   */
  RcString documentUrl;
};

}  // namespace donner::svg
