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
#include <vector>

#include "donner/script/QuickJsSymbols.h"
#include "donner/script/ScriptEngine.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGElementRef.h"
#include "quickjs.h"

namespace donner::script {

/// An object that shows one attribute of an element. It belongs to the object of the element.
enum class ElementView : std::uint8_t {
  ClassList,  ///< `element.classList`.
  Style,      ///< `element.style`.
};

/// Number of values of \ref ElementView.
inline constexpr std::size_t kElementViewCount = 2;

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

  /// Set the prototype of the objects for elements. Takes ownership of \p prototype.
  void setElementPrototype(JSContext* context, JSValue prototype);

  /// Set the prototype of the objects for a view. Takes ownership of \p prototype.
  void setViewPrototype(JSContext* context, ElementView view, JSValue prototype);

  /**
   * Set the object of the document. Takes ownership of \p object.
   *
   * @param object Object without a class of its own.
   */
  void setDocumentObject(JSValue object) { documentObject_ = object; }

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
   * @param view Which view.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue view(JSContext* context, JSValueConst elementObject, ElementView view);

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
   * @param view Which view it has to be.
   * @return The element, or `std::nullopt` if \p value is not such a view.
   */
  std::optional<svg::SVGElement> viewElement(const svg::SVGDocument& document, JSValueConst value,
                                             ElementView view) const;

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
  /// The object of one element. JavaScript objects point to it.
  struct Node {
    explicit Node(const svg::SVGElement& element) : element(element) {}

    svg::SVGElementRef element;
    JSValue object = JS_UNDEFINED;  ///< The object. \ref nodes_ owns a reference, except while
                                    ///< \ref collect runs.
    /// The views that a script used, by \ref ElementView. Owned.
    std::array<JSValue, kElementViewCount> views = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue next = JS_UNDEFINED;  ///< Next object in a removed tree. Owned. Only for
                                  ///< \ref collect.
    bool isAlive = true;          ///< Whether \ref object exists.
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
  std::array<JSClassID, kElementViewCount> viewClasses_ = {};
  JSValue documentObject_ = JS_UNDEFINED;
  std::unordered_map<Entity, std::unique_ptr<Node>> nodes_;
};

}  // namespace donner::script
