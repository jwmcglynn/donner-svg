#include "donner/script/ScriptLists.h"

#include <functional>
#include <utility>

#include "donner/base/VectorUtils.h"
#include "donner/script/DomObjects.h"
#include "donner/script/ScriptEngine.h"
#include "donner/svg/parser/TextPositionListParser.h"

namespace donner::script {

namespace {

/// Memory of a value outside of its item.
std::size_t MathBytes(const Lengthd& value) {
  return value.mathExpr ? value.mathExpr->allocatedBytes() : 0;
}

/**
 * Parse the text of an attribute. It has no values if one of them is invalid, or if \p accept
 * refuses one.
 */
std::vector<Lengthd> ParseList(ListAttribute attribute, std::string_view text,
                               const std::function<bool(const Lengthd&)>& accept) {
  std::vector<Lengthd> result;
  if (attribute == ListAttribute::Rotate) {
    if (const auto numbers = svg::parser::ParseTextRotateList(text); numbers.hasResult()) {
      for (const double number : numbers.result()) {
        result.emplace_back(number);
      }
    }
  } else if (const auto lengths = svg::parser::ParseTextLengthList(text, accept);
             lengths.hasResult()) {
    result.assign(lengths.result().begin(), lengths.result().end());
  }
  return result;
}

}  // namespace

bool ScriptListItems::start(JSContext* context) {
  JSRuntime* const runtime = JS_GetRuntime(context);
  constexpr std::array<const char*, kListItemKindCount> kNames = {"SVGLength", "SVGNumber"};
  for (std::size_t i = 0; i < kListItemKindCount; ++i) {
    const JSClassDef itemClass = {
        .class_name = kNames[i],
        .finalizer = &ScriptListItems::Finalize,
        .gc_mark = &ScriptListItems::Mark,
    };
    JS_NewClassID(runtime, &classes_[i]);
    if (JS_NewClass(runtime, classes_[i], &itemClass) != 0) {
      return false;
    }
  }
  return true;
}

JSValue ScriptListItems::create(JSContext* context, ListItemKind kind, ScriptListItem item) {
  const JSValue object = JS_NewObjectClass(context, classOf(kind));
  if (JS_IsException(object)) {
    JS_FreeValue(context, item.listObject);
    return object;
  }
  // INVARIANT: The memory limit of the engine does not count the item itself, but each one has an
  // object, which counts. A math function can be much larger than that, so setValue() counts it.
  const Lengthd value = std::exchange(item.value, Lengthd());
  item.items = this;
  auto owned = std::make_unique<ScriptListItem>(std::move(item));
  ScriptListItem& created = *owned;
  items_.emplace(&created, std::move(owned));
  JS_SetOpaque(object, &created);
  if (!setValue(context, created, value)) {
    JS_FreeValue(context, object);
    return JS_ThrowOutOfMemory(context);
  }
  return object;
}

bool ScriptListItems::setValue(JSContext* context, ScriptListItem& item, const Lengthd& value) {
  mathBytes_ -= MathBytes(item.value);
  item.value = value;
  mathBytes_ += MathBytes(item.value);
  ScriptEngine& engine = DomObjects::Of(context).engine();
  if (mathBytes_ > engine.limits().memoryBytes) {
    engine.reachLimit(ScriptErrorType::MemoryLimit);
    return false;
  }
  return true;
}

void ScriptListItems::releaseAll() {
  items_.clear();
  mathBytes_ = 0;
}

void ScriptListItems::Finalize(JSRuntime* runtime, JSValueConst value) {
  JSClassID classId = 0;
  if (auto* const item = static_cast<ScriptListItem*>(JS_GetAnyOpaque(value, &classId))) {
    JS_FreeValueRT(runtime, item->listObject);
    ScriptListItems& items = *item->items;
    items.mathBytes_ -= MathBytes(item->value);
    items.items_.erase(item);
  }
}

void ScriptListItems::Mark(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark) {
  JSClassID classId = 0;
  if (const auto* item = static_cast<const ScriptListItem*>(JS_GetAnyOpaque(value, &classId))) {
    JS_MarkValue(runtime, item->listObject, mark);
  }
}

std::string_view ScriptList::attributeName() const {
  constexpr std::array<std::string_view, 5> kNames = {"x", "y", "dx", "dy", "rotate"};
  return kNames[static_cast<std::size_t>(attribute_)];
}

std::vector<Lengthd> ScriptList::values(JSContext* context) const {
  ScriptEngine& engine = DomObjects::Of(context).engine();
  std::size_t mathBytes = 0;
  // INVARIANT: The same text has to give the same number of values each time, so the memory of
  // other values does not count here. The items share the math functions with the result.
  return ParseList(attribute_, text_, [&](const Lengthd& value) {
    mathBytes += MathBytes(value);
    if (mathBytes > engine.limits().memoryBytes) {
      engine.reachLimit(ScriptErrorType::MemoryLimit);
      return false;
    }
    return true;
  });
}

void ScriptList::synchronize(JSContext* context, const svg::SVGElement& element) {
  RcString text = element.getAttribute(attributeName()).value_or(RcString());
  if (text == text_) {
    return;
  }
  text_ = std::move(text);
  const std::vector<Lengthd> values = this->values(context);
  size_ = values.size();
  // SPEC: SVG 2, section 4.5.4, "synchronize a list interface object": only the items past the new
  // end are detached. The others stay the same objects and get the new values.
  while (items_.size() > size_) {
    const Entry entry = items_.back();
    items_.pop_back();
    entry.item->list = nullptr;
    JS_FreeValue(context, std::exchange(entry.item->listObject, JS_UNDEFINED));
    JS_FreeValue(context, entry.object);
  }
  ReleaseSpareCapacity(items_);
  for (std::size_t i = 0; i < items_.size(); ++i) {
    ScriptListItem& item = *items_[i].item;
    if (!item.items->setValue(context, item, values[i])) {
      return;
    }
  }
}

JSValue ScriptList::item(JSContext* context, ScriptListItems& items, JSValueConst self,
                         std::size_t index) {
  if (index >= size_) {
    return JS_NULL;
  }
  // INVARIANT: This creates all missing objects at once. Otherwise a loop over the list would parse
  // the whole text for each item.
  if (items_.size() < size_) {
    const std::vector<Lengthd> values = this->values(context);
    while (items_.size() < size_) {
      const std::size_t next = items_.size();
      const JSValue object =
          items.create(context, itemKind(), {values[next], this, next, JS_DupValue(context, self)});
      if (JS_IsException(object)) {
        return object;
      }
      items_.push_back({object, items.find(object, itemKind())});
    }
  }
  return JS_DupValue(context, items_[index].object);
}

void ScriptList::finalize(JSRuntime* runtime) {
  // INVARIANT: The engine can have freed the items before the list, so this uses only the objects.
  for (const Entry& entry : std::exchange(items_, {})) {
    JS_FreeValueRT(runtime, entry.object);
  }
}

void ScriptList::mark(JSRuntime* runtime, JS_MarkFunc* mark) const {
  for (const Entry& entry : items_) {
    JS_MarkValue(runtime, entry.object, mark);
  }
}

}  // namespace donner::script
