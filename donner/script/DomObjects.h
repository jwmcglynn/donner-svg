#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "donner/script/ScriptEngine.h"
#include "donner/script/ScriptEvents.h"
#include "donner/script/ScriptLists.h"
#include "donner/script/ScriptStyleSheets.h"
#include "donner/script/ScriptTimers.h"
#include "donner/script/ScriptUrls.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGElementRef.h"
#include "quickjs.h"

namespace donner::script {

/// Kinds of objects that show one attribute of an element. They belong to the object of the
/// element.
enum class ElementView : std::uint8_t {
  ClassList,       ///< `element.classList`.
  Style,           ///< `element.style`.
  AnimatedString,  ///< For example `element.className`.
  AnimatedLength,  ///< For example `rect.width`.
  Length,          ///< For example `rect.width.baseVal`.

  AnimatedLengthList,  ///< For example `text.x`.
  LengthList,          ///< For example `text.x.baseVal`.
  AnimatedNumberList,  ///< `text.rotate`.
  NumberList,          ///< `text.rotate.baseVal`.

  AnimatedNumber,  ///< `path.pathLength`.
  AnimatedRect,    ///< `svg.viewBox`.
  Rect,            ///< `svg.viewBox.baseVal`.
  RelList,         ///< `element.relList` of a link.
};

/// Number of values of \ref ElementView.
inline constexpr std::size_t kElementViewCount = 13;

/// Intrinsic geometry interface prototypes retained independently of `globalThis`.
enum class GeometryInterface : std::uint8_t {
  DOMPoint,
  DOMMatrix,
  DOMRect,
};

/// Number of values of \ref GeometryInterface.
inline constexpr std::size_t kGeometryInterfaceCount = 3;

/// A function of a script that waits for an event.
struct ScriptListener {
  std::uint64_t id;            ///< Never used again for another listener.
  JSValue type;                ///< Name of the event, as a string of the engine. Owned.
  JSValue callback;            ///< The function, or an object with `handleEvent`. Owned.
  bool capture;                ///< See \ref svg::EventListenerOptions::capture.
  bool once;                   ///< See \ref svg::EventListenerOptions::once.
  svg::ListenerHandle handle;  ///< The listener in the document that calls this one.
};

/**
 * The JavaScript objects of the elements of one document.
 *
 * An element has at most one object, which stays the same as long as a script can reach it. So
 * scripts can compare elements and store their own properties on them.
 *
 * Elements that were removed from the document need special care: a script can hold an element of a
 * removed tree, and through it all others. \ref collect finds the removed trees that nothing holds.
 */
class DomObjects {
public:
  /// Constructor. \ref start has to be called before all other functions.
  explicit DomObjects(const svg::SVGDocument& document);

  /// Destructor. The engine must be deleted before.
  ~DomObjects();

  DomObjects(const DomObjects&) = delete;
  DomObjects& operator=(const DomObjects&) = delete;

  /// Get the objects that belong to \p context.
  static DomObjects& Of(JSContext* context);

  /**
   * Register the classes of the objects.
   *
   * @param context Context of \p engine.
   * @param engine Engine that owns the objects.
   * @return Whether there was enough memory.
   */
  bool start(JSContext* context, ScriptEngine& engine);

  /// Engine that owns the objects.
  ScriptEngine& engine() const { return *engine_; }

  /// The document, or `std::nullopt` if it was deleted.
  std::optional<svg::SVGDocument> document() const;

  /// Set the prototype of the objects for elements of a type. Takes ownership of \p prototype.
  void setElementPrototype(svg::ElementType type, JSValue prototype) {
    elementPrototypes_[static_cast<std::size_t>(type)] = prototype;
  }

  /// Get the prototype of the objects for elements of a type.
  JSValueConst elementPrototype(svg::ElementType type) const {
    return elementPrototypes_[static_cast<std::size_t>(type)];
  }

  /// Set an intrinsic geometry interface prototype. Takes ownership of \p prototype.
  void setGeometryPrototype(JSContext* context, GeometryInterface geometryInterface,
                            JSValue prototype);

  /// Get a borrowed intrinsic geometry interface prototype.
  JSValueConst geometryPrototype(GeometryInterface geometryInterface) const {
    return geometryPrototypes_[static_cast<std::size_t>(geometryInterface)];
  }

  /// Set the prototype of the objects for a view. Takes ownership of \p prototype.
  void setViewPrototype(JSContext* context, ElementView view, JSValue prototype);

  /// Function run once on each newly created view object; returns false on failure.
  using ViewInitializer = bool (*)(JSContext* context, JSValueConst object);

  /// Register a per-instance initializer for views of kind \p view.
  void setViewInitializer(ElementView view, ViewInitializer initializer) {
    viewInitializers_[static_cast<std::size_t>(view)] = initializer;
  }

  /**
   * Set the object of the document. Takes ownership of \p object.
   *
   * @param object Object without a class of its own.
   */
  void setDocumentObject(JSValue object) { documentObject_ = object; }

  /// Set the constructor `Function`, which a script can replace later. Takes ownership.
  void setFunctionConstructor(JSValue constructor) { functionConstructor_ = constructor; }

  /// The constructor `Function`.
  JSValueConst functionConstructor() const { return functionConstructor_; }

  /// Set `Symbol.iterator`, because a script can replace `Symbol` later. Takes ownership.
  void setIteratorSymbol(JSValue symbol) { iteratorSymbol_ = symbol; }

  /// The symbol `Symbol.iterator`.
  JSValueConst iteratorSymbol() const { return iteratorSymbol_; }

  /// Get the object of the document. The caller owns the result.
  JSValue documentObject(JSContext* context) const { return JS_DupValue(context, documentObject_); }

  /// Whether \p value is the object of the document.
  bool isDocumentObject(JSContext* context, JSValueConst value) const {
    return JS_IsStrictEqual(context, value, documentObject_);
  }

  /**
   * Get the object of an element, and create it if there is none.
   *
   * The caller must not hold access to the document, because this can remove elements.
   *
   * @param context Context of the engine.
   * @param element Element of the document.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue wrap(JSContext* context, const svg::SVGElement& element);

  /**
   * Get a view of an element. It is the same object for each call.
   *
   * @param context Context of the engine.
   * @param elementObject Object of the element.
   * @param view Kind of view.
   * @param attribute Which attribute it shows, for a kind that is used for several ones.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue view(JSContext* context, JSValueConst elementObject, ElementView view,
               std::size_t attribute = 0);

  /**
   * Get the element of an object.
   *
   * @param document The document.
   * @param value Any value.
   * @return The element, or `std::nullopt` if \p value is not the object of an element.
   */
  std::optional<svg::SVGElement> element(const svg::SVGDocument& document,
                                         JSValueConst value) const;

  /**
   * Get the element of a view.
   *
   * @param document The document.
   * @param value Any value.
   * @param view Which kind of view it has to be.
   * @return The element, or `std::nullopt` if \p value is not such a view.
   */
  std::optional<svg::SVGElement> viewElement(const svg::SVGDocument& document, JSValueConst value,
                                             ElementView view) const;

  /// Get the attribute that a view shows. \p value must be a view of this kind.
  std::size_t viewAttribute(JSValueConst value, ElementView view) const;

  /// Get the state of a list. \p value must be a view of this kind, which has to be `LengthList` or
  /// `NumberList`.
  ScriptList& list(JSValueConst value, ElementView view) const;

  /// Update the lists of an element after a script changed one of its attributes.
  void synchronizeLists(JSContext* context, const svg::SVGElement& element) const;

  /// Objects of the items of lists.
  ScriptListItems& listItems() { return listItems_; }

  /// Objects of the events.
  ScriptEvents& events() { return events_; }

  /// Objects of the class `URL`.
  ScriptUrls& urls() { return urls_; }

  /// Objects of the style sheets.
  ScriptStyleSheets& styleSheets() { return styleSheets_; }

  /// Get the result of \ref setStyleSheetOf, or `undefined`. \p elementObject must be the object of
  /// an element.
  JSValueConst styleSheetOf(JSValueConst elementObject) const {
    return static_cast<const Node*>(JS_GetOpaque(elementObject, elementClass_))->styleSheet;
  }

  /// Keep the object of a style sheet as long as the object of its element. Takes ownership of
  /// \p sheet.
  void setStyleSheetOf(JSContext* context, JSValueConst elementObject, JSValue sheet) const {
    auto* node = static_cast<Node*>(JS_GetOpaque(elementObject, elementClass_));
    JS_FreeValue(context, std::exchange(node->styleSheet, sheet));
  }

  /// Functions that wait for a time.
  ScriptTimers& timers() { return timers_; }

  /**
   * Get the listeners that scripts added to an object.
   *
   * @param context Context of the engine.
   * @param target Any value.
   * @return The listeners, or null if \p target is not the document or an element. Valid until the
   *     object of the element is freed.
   */
  std::vector<ScriptListener>* listeners(JSContext* context, JSValueConst target);

  /**
   * Get the listeners that scripts added to an element.
   *
   * @param element The element, or null for the document.
   * @return The listeners, or null if the element has no object.
   */
  std::vector<ScriptListener>* listeners(Entity element);

  /**
   * Check that a script may add a listener. Removes elements that nothing uses if that is
   * necessary. Reaches \ref ScriptErrorType::ListenerLimit if not.
   *
   * @param context Context of the engine.
   * @param document The document.
   * @return Whether the listener can be added.
   */
  bool reserveListener(JSContext* context, const svg::SVGDocument& document);

  /// Add a listener to a result of \ref listeners. Takes ownership of its values.
  void addListener(std::vector<ScriptListener>& listeners, const ScriptListener& listener);

  /// Take a listener out of a result of \ref listeners and free its values.
  void eraseListener(JSContext* context, std::vector<ScriptListener>& listeners,
                     std::vector<ScriptListener>::iterator listener);

  /// Get a number for a new listener.
  std::uint64_t nextListenerId() { return ++lastListenerId_; }

  /// Set the function that gets the errors of listeners.
  void setErrorHandler(std::function<void(const ScriptError&)> handler) {
    onError_ = std::move(handler);
  }

  /// Report the result of a call that the engine did not start itself.
  void report(const std::optional<ScriptError>& error) const;

  /// Points to this object until it is deleted, and then to null.
  std::shared_ptr<DomObjects* const> link() const { return link_; }

  /**
   * Check that a script may add nodes. Removes elements that nothing uses if that is necessary.
   * Reaches \ref ScriptErrorType::NodeLimit if not.
   *
   * @param context Context of the engine.
   * @param document The document.
   * @param count Number of new elements and texts.
   * @return Whether they can be added.
   */
  bool reserveNodes(JSContext* context, const svg::SVGDocument& document, std::size_t count);

  /**
   * Check that a script may add text to the document, in the same way as \ref reserveNodes.
   * Reaches \ref ScriptErrorType::WriteLimit if not.
   *
   * @param context Context of the engine.
   * @param document The document.
   * @param bytes Length of the new names, values and texts.
   * @param attributes Number of new attributes.
   * @return Whether they can be added.
   */
  bool reserveText(JSContext* context, const svg::SVGDocument& document, std::size_t bytes,
                   std::size_t attributes);

  /**
   * Count the copy of an argument that a running call makes. Reaches
   * \ref ScriptErrorType::MemoryLimit if the copies of all running calls take too much memory.
   *
   * @param bytes Size of the copy.
   * @return Whether the call can make it. If so, it has to call \ref releaseArgumentBytes later.
   */
  bool reserveArgumentBytes(std::size_t bytes);

  /// Give back what \ref reserveArgumentBytes counted. \p bytes is the size of all copies of one
  /// call.
  void releaseArgumentBytes(std::size_t bytes) { argumentBytes_ -= bytes; }

  /**
   * Free the removed trees that neither scripts nor C++ code can reach.
   *
   * The caller must not hold access to the document.
   *
   * @param context Context of the engine.
   * @param document The document.
   */
  void collect(JSContext* context, const svg::SVGDocument& document);

  /// Release the elements after the engine freed all objects.
  void releaseAll();

  /// Number of elements that have an object.
  std::size_t size() const { return nodes_.size(); }

private:
  struct Node;

  /// The object of one view. A JavaScript object points to it.
  struct View {
    Node* node;
    ElementView kind;
    std::size_t attribute;          ///< See \ref view.
    JSValue object = JS_UNDEFINED;  ///< Owned.

    std::unique_ptr<ScriptList> list = nullptr;  ///< See \ref DomObjects::list.
  };

  /// The object of one element. JavaScript objects point to it.
  struct Node {
    explicit Node(const svg::SVGElement& element) : element(element) {}

    svg::SVGElementRef element;
    JSValue object = JS_UNDEFINED;  ///< The object. \ref nodes_ owns a reference, except while
                                    ///< \ref collect runs.
    /// The views that a script used. Each has its own allocation, because objects point to it.
    std::vector<std::unique_ptr<View>> views;
    JSValue styleSheet = JS_UNDEFINED;      ///< See \ref setStyleSheetOf. Owned.
    JSValue next = JS_UNDEFINED;            ///< Next object in a removed tree. Owned. Only for
                                            ///< \ref collect.
    std::vector<ScriptListener> listeners;  ///< In the order in which they were added.
    bool isAlive = true;                    ///< Whether \ref object exists.
  };

  /// The objects of each removed tree.
  using RemovedTrees = std::vector<std::vector<Node*>>;

  /// Get the removed trees to which only the objects in \ref nodes_ refer.
  RemovedTrees removedTrees(const svg::SVGDocument& document) const;

  /// Give up the references to the objects of a tree. The objects then refer to each other in a
  /// ring, because a script that has one of them can reach the others.
  static void OfferToEngine(JSContext* context, std::span<Node* const> tree);

  /// Undo \ref OfferToEngine, if the engine did not free the objects.
  static void TakeBack(JSContext* context, std::span<Node* const> tree);

  /// Remove the nodes whose objects do not exist any more, and return their elements.
  std::vector<svg::SVGElementRef> takeDeadNodes();

  static void FinalizeElement(JSRuntime* runtime, JSValueConst value);
  static void MarkElement(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark);
  static void FinalizeView(JSRuntime* runtime, JSValueConst value);
  static void MarkView(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark);

  /// How much of something scripts can add to the document.
  struct Quota {
    /// Function that measures how much there is in a document.
    using Measure = std::size_t (*)(const svg::SVGDocument& document);

    /// Create a quota for \p document. The limit is set later.
    Quota(const svg::SVGDocument& document, Measure measure, ScriptErrorType error)
        : measure(measure), initial(measure(document)), maximum(initial), error(error) {}

    Measure measure;      ///< Measures how much there is.
    std::size_t initial;  ///< How much there was before the first script.
    /// How much there is, or more. \ref reserve measures it only if it has to, so what other code
    /// added since the last time is missing.
    std::size_t maximum;
    std::size_t limit = 0;  ///< How much scripts can add.
    ScriptErrorType error;  ///< What to report if they add more.
  };

  /// Count \p count more in \p quota. Returns false if that is too much.
  bool reserve(JSContext* context, const svg::SVGDocument& document, Quota& quota,
               std::size_t count);

  std::weak_ptr<svg::DocumentState> document_;
  Quota nodeQuota_;
  Quota textQuota_;
  std::size_t argumentBytes_ = 0;  ///< Size of the arguments that running calls have copied.
  ScriptEngine* engine_ = nullptr;
  std::size_t collectAtBytes_ = 0;  ///< Memory use at which \ref wrap calls \ref collect.
  JSClassID elementClass_ = 0;
  std::array<JSValue, svg::kElementTypeCount> elementPrototypes_;  ///< By \ref svg::ElementType.
  std::array<JSValue, kGeometryInterfaceCount> geometryPrototypes_ = {JS_UNDEFINED, JS_UNDEFINED,
                                                                      JS_UNDEFINED};
  std::array<ViewInitializer, kElementViewCount> viewInitializers_ = {};
  std::array<JSClassID, kElementViewCount> viewClasses_ = {};
  JSValue documentObject_ = JS_UNDEFINED;
  JSValue functionConstructor_ = JS_UNDEFINED;
  JSValue iteratorSymbol_ = JS_UNDEFINED;
  std::unordered_map<Entity, std::unique_ptr<Node>> nodes_;
  ScriptEvents events_;
  ScriptListItems listItems_;
  ScriptStyleSheets styleSheets_;
  ScriptTimers timers_;
  ScriptUrls urls_;
  std::vector<ScriptListener> documentListeners_;
  std::size_t listenerCount_ = 0;  ///< Listeners of the document and of all \ref nodes_.
  std::uint64_t lastListenerId_ = 0;
  std::function<void(const ScriptError&)> onError_;
  std::shared_ptr<DomObjects*> link_ = std::make_shared<DomObjects*>(this);
};

}  // namespace donner::script
