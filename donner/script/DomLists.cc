#include "donner/script/DomLists.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/script/DomIndexes.h"

namespace donner::script {

namespace {

/// Get the list that the function was called on, with its current items. If it is not a list of
/// this kind, throws and returns null.
template <ElementView kView>
ScriptList* ThisList(DomCall& call) {
  const std::optional<svg::SVGElement> element = call.thisView(kView);
  if (!element) {
    return nullptr;
  }
  ScriptList& list = call.objects().list(call.self(), kView);
  list.synchronize(call.context(), *element);
  return &list;
}

/// Get the item at the index in the first argument, or `null` if there is none.
template <ElementView kView>
JSValue ItemAt(DomCall& call) {
  ScriptList* const list = ThisList<kView>(call);
  std::uint32_t index = 0;
  if (list == nullptr || JS_ToUint32(call.context(), &index, call.argument(0)) < 0) {
    return JS_EXCEPTION;
  }
  return list->item(call.context(), call.objects().listItems(), call.self(), index);
}

template <ElementView kView>
JSValue GetItem(DomCall& call) {
  const JSValue item = ItemAt<kView>(call);
  return JS_IsNull(item) ? call.fail({DomErrorType::IndexSizeError, "There is no such item"})
                         : item;
}

template <ElementView kView>
JSValue ItemCount(DomCall& call) {
  const ScriptList* const list = ThisList<kView>(call);
  return list != nullptr ? JS_NewUint32(call.context(), static_cast<std::uint32_t>(list->size()))
                         : JS_EXCEPTION;
}

template <ElementView kAnimated, ElementView kList, bool kReadOnly>
JSValue GetList(DomCall& call) {
  return GetPartOfView(call, kAnimated, kList, [](std::size_t attribute) {
    return ScriptList::NumberOf(attribute, kReadOnly);
  });
}

/// Get the `SVGNumber` that the function was called on. If it is something else, throws and returns
/// null.
ScriptListItem* ThisNumber(DomCall& call) {
  ScriptListItem* const number = ThisListItem(call, ListItemKind::Number);
  if (number == nullptr) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return number;
}

JSValue GetNumberValue(DomCall& call) {
  const ScriptListItem* const number = ThisNumber(call);
  return number != nullptr ? JS_NewFloat64(call.context(), number->value.value) : JS_EXCEPTION;
}

JSValue SetNumberValue(DomCall& call) {
  ScriptListItem* const number = ThisNumber(call);
  if (number != nullptr && IsReadOnly(*number)) {
    return call.fail({DomErrorType::NoModificationAllowedError, "The animated value is read-only"});
  }
  const std::optional<double> value = number != nullptr ? call.number(0) : std::nullopt;
  return value ? WriteListItem(call, *number, Lengthd(*value)) : JS_EXCEPTION;
}

template <ElementView kAnimated, ElementView kList>
constexpr std::array kAnimatedListMembers = {
    Property<&GetList<kAnimated, kList, true>>("animVal"),
    Property<&GetList<kAnimated, kList, false>>("baseVal"),
};

template <ElementView kView>
constexpr std::array kListMembers = {
    Property<&ItemCount<kView>>("length"),
    Property<&ItemCount<kView>>("numberOfItems"),
    Method<&GetItem<kView>, 1>("getItem"),
};

constexpr std::array kNumberMembers = {
    WritableProperty<&GetNumberValue, &SetNumberValue>("value"),
};

/// Create the two classes for the attributes with one kind of items.
template <ElementView kAnimated, ElementView kList>
void AddListClass(ClassBuilder& builder, const char* animatedName, const char* name) {
  DomObjects& objects = DomObjects::Of(builder.context());
  const JSValue animatedList = builder.addClass(animatedName, JS_NULL);
  builder.addMembers(animatedList, kAnimatedListMembers<kAnimated, kList>);
  objects.setViewPrototype(builder.context(), kAnimated, animatedList);
  const JSValue list = builder.addClass(name, JS_NULL);
  builder.addMembers(list, kListMembers<kList>);
  objects.setViewPrototype(builder.context(), kList, list);
}

}  // namespace

ScriptListItem* ThisListItem(DomCall& call, ListItemKind kind) {
  ScriptListItem* const item = call.objects().listItems().find(call.self(), kind);
  if (item != nullptr && item->list != nullptr) {
    item->list->synchronize(call.context(), *ElementOfItem(call, *item));
  }
  return item;
}

bool IsReadOnly(const ScriptListItem& item) {
  return item.list != nullptr && item.list->isReadOnly();
}

std::optional<svg::SVGElement> ElementOfItem(DomCall& call, const ScriptListItem& item) {
  if (item.list == nullptr) {
    return std::nullopt;
  }
  return call.objects().viewElement(call.document(), item.listObject,
                                    item.list->itemKind() == ListItemKind::Number
                                        ? ElementView::NumberList
                                        : ElementView::LengthList);
}

JSValue WriteListItem(DomCall& call, ScriptListItem& item, const Lengthd& value) {
  std::optional<svg::SVGElement> element = ElementOfItem(call, item);
  if (!element) {
    item.items->setValue(call.context(), item, value);
    return JS_UNDEFINED;
  }
  // INVARIANT: The list knows the same text as the item, so it has a value at this index.
  std::vector<Lengthd> values = item.list->values(call.context());
  values[item.index] = value;
  std::string text;
  for (const Lengthd& other : values) {
    text += text.empty() ? "" : " ";
    text += std::string_view(other.toRcString());
  }
  return call.writeAttribute(*element, item.list->attributeName(), text);
}

JSClassExoticMethods& ListIndexes(ListItemKind kind) {
  return kind == ListItemKind::Number ? IndexProperties<&ItemAt<ElementView::NumberList>,
                                                        &ItemCount<ElementView::NumberList>>()
                                      : IndexProperties<&ItemAt<ElementView::LengthList>,
                                                        &ItemCount<ElementView::LengthList>>();
}

void AddListClasses(ClassBuilder& builder) {
  JSContext* const context = builder.context();
  AddListClass<ElementView::AnimatedLengthList, ElementView::LengthList>(
      builder, "SVGAnimatedLengthList", "SVGLengthList");
  AddListClass<ElementView::AnimatedNumberList, ElementView::NumberList>(
      builder, "SVGAnimatedNumberList", "SVGNumberList");
  const JSValue number = builder.addClass("SVGNumber", JS_NULL);
  builder.addMembers(number, kNumberMembers);
  DomObjects::Of(context).listItems().setPrototype(context, ListItemKind::Number, number);
}

}  // namespace donner::script
