#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/RcString.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/svg/SVGElement.h"
#include "quickjs.h"

namespace donner::script {

class ScriptList;
class ScriptListItems;

/// Attributes that scripts see as a list.
enum class ListAttribute : std::uint8_t { X, Y, Dx, Dy, Rotate };

/// Classes of the items of a list.
enum class ListItemKind : std::uint8_t {
  Length,  ///< `SVGLength`.
  Number,  ///< `SVGNumber`.
};

/// Number of values of \ref ListItemKind.
inline constexpr std::size_t kListItemKindCount = 2;

/// An item that a script got from a list. A JavaScript object points to it.
struct ScriptListItem {
  /// The value. A number is a length without a unit. Change it with \ref
  /// ScriptListItems::setValue, which counts its memory.
  Lengthd value;
  /// The list, or null if the item is detached. Then it belongs to no element, and a change of it
  /// does not change the document.
  ScriptList* list = nullptr;
  std::size_t index = 0;              ///< Index in \ref list.
  JSValue listObject = JS_UNDEFINED;  ///< Object of \ref list, which keeps it alive. Owned.
  ScriptListItems* items = nullptr;   ///< Counts the memory of \ref value.
};

/// The JavaScript objects of the items of all lists.
class ScriptListItems {
public:
  /// Constructor. \ref start has to be called before all other functions.
  ScriptListItems() = default;

  ScriptListItems(const ScriptListItems&) = delete;
  ScriptListItems& operator=(const ScriptListItems&) = delete;

  /// Register the classes of the objects. Returns whether there was enough memory.
  bool start(JSContext* context);

  /// Set the prototype of the objects of a class. Takes ownership of \p prototype.
  void setPrototype(JSContext* context, ListItemKind kind, JSValue prototype) const {
    JS_SetClassProto(context, classOf(kind), prototype);
  }

  /**
   * Create an object.
   *
   * @param context Context of the engine.
   * @param kind Class of the object.
   * @param item The item. The object takes ownership of its `listObject`.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue create(JSContext* context, ListItemKind kind, ScriptListItem item);

  /**
   * Change the value of an item. Reaches \ref ScriptErrorType::MemoryLimit if the math functions
   * of all items take too much memory.
   *
   * @param context Context of the engine.
   * @param item Item of an object.
   * @param value New value.
   * @return Whether there was enough memory.
   */
  bool setValue(JSContext* context, ScriptListItem& item, const Lengthd& value);

  /// Forget all items after the engine freed all objects.
  void releaseAll();

  /// Get the item of an object, or null if \p value is something else.
  ScriptListItem* find(JSValueConst value, ListItemKind kind) const {
    return static_cast<ScriptListItem*>(JS_GetOpaque(value, classOf(kind)));
  }

private:
  JSClassID classOf(ListItemKind kind) const { return classes_[static_cast<std::size_t>(kind)]; }

  static void Finalize(JSRuntime* runtime, JSValueConst value);
  static void Mark(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark);

  std::array<JSClassID, kListItemKindCount> classes_ = {};
  /// All items. The engine frees its objects without their finalizers when it ends, so the objects
  /// cannot own the items.
  std::unordered_map<const ScriptListItem*, std::unique_ptr<ScriptListItem>> items_;
  std::size_t mathBytes_ = 0;  ///< Memory of the math functions in the values of all items.
};

/**
 * The state of one list object, such as `text.x.baseVal`.
 *
 * The attribute has the values. The list only knows its text from the last time, and the objects of
 * the items, which stay the same as long as the list has an item at their index.
 */
class ScriptList {
public:
  /// Get the number of a list among the lists of its element.
  static constexpr std::size_t NumberOf(std::size_t attribute, bool isReadOnly) {
    return attribute * 2 + (isReadOnly ? 1 : 0);
  }

  /// Create the state of the list with a result of \ref NumberOf.
  explicit ScriptList(std::size_t number)
      : attribute_(static_cast<ListAttribute>(number / 2)), isReadOnly_(number % 2 == 1) {}

  ScriptList(const ScriptList&) = delete;
  ScriptList& operator=(const ScriptList&) = delete;

  /// The attribute with the values.
  ListAttribute attribute() const { return attribute_; }

  /// Name of \ref attribute.
  std::string_view attributeName() const;

  /// Class of the items.
  ListItemKind itemKind() const {
    return attribute_ == ListAttribute::Rotate ? ListItemKind::Number : ListItemKind::Length;
  }

  /// Whether this is `animVal`.
  bool isReadOnly() const { return isReadOnly_; }

  /// Number of items.
  std::size_t size() const { return size_; }

  /**
   * Get the values of all items. Reaches \ref ScriptErrorType::MemoryLimit if their math functions
   * take too much memory, and then there are none.
   *
   * @param context Context of the engine.
   */
  std::vector<Lengthd> values(JSContext* context) const;

  /**
   * Give the items the values of the attribute, and detach those that it does not have any more.
   *
   * @param context Context of the engine.
   * @param element Element of the list.
   */
  void synchronize(JSContext* context, const svg::SVGElement& element);

  /**
   * Get an item. It is the same object for each call.
   *
   * @param context Context of the engine.
   * @param items Creates the objects.
   * @param self Object of this list.
   * @param index Index of the item.
   * @return The object, which the caller owns, `null` if there is no such item, or an exception.
   */
  JSValue item(JSContext* context, ScriptListItems& items, JSValueConst self, std::size_t index);

  /// Free the references to the objects when the object of this list is freed.
  void finalize(JSRuntime* runtime);

  /// Tell the engine which objects this list refers to.
  void mark(JSRuntime* runtime, JS_MarkFunc* mark) const;

private:
  /// An item with an object.
  struct Entry {
    JSValue object;        ///< Owned.
    ScriptListItem* item;  ///< Part of \ref object.
  };

  ListAttribute attribute_;
  bool isReadOnly_;
  RcString text_;             ///< Text of the attribute at the last \ref synchronize.
  std::size_t size_ = 0;      ///< Number of values in \ref text_.
  std::vector<Entry> items_;  ///< The first items. The others have no object yet.
};

}  // namespace donner::script
