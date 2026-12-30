#include "donner/script/DomTokenList.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/script/DomCall.h"
#include "donner/svg/AttributeTokenList.h"
#include "donner/svg/SVGElement.h"

namespace donner::script {

namespace {

using svg::AttributeTokenList;
using svg::SVGElement;

/// The list that a function was called on.
struct TokenList {
  ElementView view;            ///< Which list of the element this is.
  SVGElement element;          ///< The element.
  std::string_view attribute;  ///< Name of the attribute with the names.
  AttributeTokenList tokens;   ///< The names.
};

/// Get the list that the function was called on. If there is none, throws and returns nothing.
std::optional<TokenList> ThisList(DomCall& call) {
  for (const ElementView view : {ElementView::ClassList, ElementView::RelList}) {
    if (const std::optional<SVGElement> element =
            call.objects().viewElement(call.document(), call.self(), view)) {
      const std::string_view attribute = view == ElementView::ClassList ? "class" : "rel";
      return TokenList{view, *element, attribute, AttributeTokenList(*element, attribute)};
    }
  }
  JS_ThrowTypeError(call.context(), "Illegal invocation");
  return std::nullopt;
}

/// Count the text that a function writes when it adds \p token to \p list.
bool CountChange(DomCall& call, const TokenList& list, std::string_view token) {
  return call.countWritten(list.tokens.text().size() + token.size(), /*attributes=*/1);
}

JSValue GetClassList(DomCall& call) {
  return call.thisElement()
             ? call.objects().view(call.context(), call.self(), ElementView::ClassList)
             : JS_EXCEPTION;
}

JSValue SetClassList(DomCall& call) {
  // SPEC: DOM: `classList` has `[PutForwards=value]`, so this sets the attribute.
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(*element, "class", *value) : JS_EXCEPTION;
}

/// Add or remove all names that are arguments.
JSValue ChangeTokens(DomCall& call,
                     Expected<void, DomError> (AttributeTokenList::*change)(std::string_view)) {
  std::optional<TokenList> list = ThisList(call);
  if (!list) {
    return JS_EXCEPTION;
  }
  std::vector<std::string> tokens;
  Expected<void, DomError> check;
  for (std::size_t i = 0; i < call.argumentCount(); ++i) {
    std::optional<std::string> token = call.text(i);
    if (!token) {
      return JS_EXCEPTION;
    }
    if (check.has_value()) {
      check = AttributeTokenList::CheckToken(*token);
    }
    tokens.push_back(*std::move(token));
  }
  // SPEC: DOM, DOMTokenList `add` and `remove`: a wrong name keeps the others from being used.
  if (!check.has_value()) {
    return call.fail(check.error());
  }
  for (const std::string& token : tokens) {
    if (!CountChange(call, *list, token)) {
      return DomCall::limitReached();
    }
    const Expected<void, DomError> result = (list->tokens.*change)(token);
    if (!result.has_value()) {
      return call.fail(result.error());
    }
  }
  return JS_UNDEFINED;
}

JSValue AddTokens(DomCall& call) {
  return ChangeTokens(call, &AttributeTokenList::add);
}

JSValue RemoveTokens(DomCall& call) {
  return ChangeTokens(call, &AttributeTokenList::remove);
}

JSValue ToggleToken(DomCall& call) {
  std::optional<TokenList> list = ThisList(call);
  const std::optional<std::string> token = list ? call.text(0) : std::nullopt;
  if (!token) {
    return JS_EXCEPTION;
  }
  return CountChange(call, *list, *token)
             ? call.result(list->tokens.toggle(*token, call.forceArgument()))
             : DomCall::limitReached();
}

JSValue ReplaceToken(DomCall& call) {
  std::optional<TokenList> list = ThisList(call);
  const std::optional<std::string> token = list ? call.text(0) : std::nullopt;
  const std::optional<std::string> newToken = token ? call.text(1) : std::nullopt;
  if (!newToken) {
    return JS_EXCEPTION;
  }
  return CountChange(call, *list, *newToken) ? call.result(list->tokens.replace(*token, *newToken))
                                             : DomCall::limitReached();
}

JSValue ContainsToken(DomCall& call) {
  const std::optional<TokenList> list = ThisList(call);
  const std::optional<std::string> token = list ? call.text(0) : std::nullopt;
  return token ? call.result(list->tokens.contains(*token)) : JS_EXCEPTION;
}

// SPEC: https://dom.spec.whatwg.org/#dom-domtokenlist-supports, with the names that
// https://html.spec.whatwg.org/#linkTypes gives an effect on a link.
JSValue SupportsToken(DomCall& call) {
  constexpr std::array<std::string_view, 3> kLinkTypes = {"noopener", "noreferrer", "opener"};
  const std::optional<TokenList> list = ThisList(call);
  const std::optional<std::string> token = list ? call.text(0) : std::nullopt;
  if (!token) {
    return JS_EXCEPTION;
  }
  if (list->view != ElementView::RelList) {
    return JS_ThrowTypeError(call.context(), "The list has no supported names");
  }
  return call.result(std::ranges::find(kLinkTypes, StringUtils::ToLowerAscii(*token)) !=
                     kLinkTypes.end());
}

JSValue TokenAt(DomCall& call) {
  const std::optional<TokenList> list = ThisList(call);
  std::uint32_t index = 0;
  if (!list || JS_ToUint32(call.context(), &index, call.argument(0)) < 0) {
    return JS_EXCEPTION;
  }
  const Expected<std::vector<RcString>, DomError> tokens = list->tokens.tokens();
  if (!tokens.has_value()) {
    return call.fail(tokens.error());
  }
  return index < tokens.value().size() ? call.result(std::string_view(tokens.value()[index]))
                                       : JS_NULL;
}

JSValue TokenCount(DomCall& call) {
  const std::optional<TokenList> list = ThisList(call);
  if (!list) {
    return JS_EXCEPTION;
  }
  const Expected<std::vector<RcString>, DomError> tokens = list->tokens.tokens();
  return tokens.has_value()
             ? JS_NewUint32(call.context(), static_cast<std::uint32_t>(tokens.value().size()))
             : call.fail(tokens.error());
}

JSValue GetText(DomCall& call) {
  const std::optional<TokenList> list = ThisList(call);
  return list ? call.result(std::string_view(list->tokens.text())) : JS_EXCEPTION;
}

JSValue SetText(DomCall& call) {
  std::optional<TokenList> list = ThisList(call);
  const std::optional<std::string> value = list ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(list->element, list->attribute, *value) : JS_EXCEPTION;
}

/**
 * Convert the name of a property to an array index, which is less than 2^32 - 1.
 *
 * @param context Context of the engine.
 * @param property Name of the property.
 * @param[out] index The index.
 * @return 1 if the name is an index, 0 if not, or -1 after throwing.
 */
int ToIndex(JSContext* context, JSAtom property, std::uint32_t& index) {
  const JSValue name = JS_AtomToValue(context, property);
  if (!JS_IsString(name)) {
    JS_FreeValue(context, name);
    return JS_IsException(name) ? -1 : 0;
  }
  const int status = JS_ToUint32(context, &index, name);
  JS_FreeValue(context, name);
  const JSAtom atom = status == 0 ? JS_NewAtomUInt32(context, index) : JS_ATOM_NULL;
  if (atom == JS_ATOM_NULL) {
    return -1;
  }
  JS_FreeAtom(context, atom);
  // INVARIANT: Equal names have equal atoms, so this refuses a name such as `length` or `01`.
  return atom == property && index != std::numeric_limits<std::uint32_t>::max() ? 1 : 0;
}

/**
 * Get a property of a list whose name is an index.
 *
 * @param context Context of the engine.
 * @param[out] descriptor The property, or null if only its existence matters.
 * @param object The list.
 * @param property Name of the property.
 * @return 1 if there is such a property, 0 if not, or -1 after throwing.
 */
int GetIndexedToken(JSContext* context, JSPropertyDescriptor* descriptor, JSValueConst object,
                    JSAtom property) {
  std::uint32_t index = 0;
  if (const int status = ToIndex(context, property, index); status != 1) {
    return status;
  }
  JSValue argument = JS_NewUint32(context, index);
  const JSValue token = DomCall::Invoke<&TokenAt>(context, object, 1, &argument);
  if (JS_IsException(token) || JS_IsNull(token)) {
    return JS_IsException(token) ? -1 : 0;
  }
  if (descriptor == nullptr) {
    JS_FreeValue(context, token);
    return 1;
  }
  *descriptor = {
      .flags = JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE,
      .value = token,
      .getter = JS_UNDEFINED,
      .setter = JS_UNDEFINED,
  };
  return 1;
}

/**
 * List the properties whose names are indexes.
 *
 * @param context Context of the engine.
 * @param[out] names The names. The engine frees them.
 * @param[out] count Number of names.
 * @param object The list.
 * @return 0, or -1 after throwing.
 */
int ListIndexes(JSContext* context, JSPropertyEnum** names, std::uint32_t* count,
                JSValueConst object) {
  const JSValue length = DomCall::Invoke<&TokenCount>(context, object, 0, nullptr);
  std::uint32_t size = 0;
  if (JS_IsException(length) || JS_ToUint32(context, &size, length) < 0) {
    return -1;
  }
  auto* const indexes = static_cast<JSPropertyEnum*>(
      js_malloc(context, sizeof(JSPropertyEnum) * std::max<std::size_t>(size, 1)));
  if (indexes == nullptr) {
    return -1;
  }
  for (std::uint32_t i = 0; i < size; ++i) {
    indexes[i] = {.is_enumerable = true, .atom = JS_NewAtomUInt32(context, i)};
    if (indexes[i].atom == JS_ATOM_NULL) {
      JS_FreePropertyEnum(context, indexes, i);
      return -1;
    }
  }
  *names = indexes;
  *count = size;
  return 0;
}

/// Delete a property that is not an ordinary one. Returns 0 if it is a name of the list, which
/// stays, 1 if there is no such property, or -1 after throwing.
int DeleteIndexedToken(JSContext* context, JSValueConst object, JSAtom property) {
  const int exists = GetIndexedToken(context, nullptr, object, property);
  return exists < 0 ? -1 : 1 - exists;
}

/**
 * Refuse to define a property.
 *
 * @param context Context of the engine.
 * @param property Name of the property.
 * @param flags Flags of the engine, which tell whether to throw.
 * @return 0, or -1 after throwing.
 */
int RefuseProperty(JSContext* context, JSAtom property, int flags) {
  // WORKAROUND: Only the engine can tell whether the running code is in strict mode, where a
  // refused assignment throws. So this defines the property on an object that cannot have new ones.
  const JSValue object = JS_NewObject(context);
  if (JS_IsException(object)) {
    return -1;
  }
  const int status = JS_PreventExtensions(context, object) < 0
                         ? -1
                         : JS_DefineProperty(context, object, property, JS_UNDEFINED, JS_UNDEFINED,
                                             JS_UNDEFINED, flags);
  JS_FreeValue(context, object);
  return status;
}

/// Define a property, unless its name is an index. Assigning to a property that does not exist
/// calls this too. The parameters are those of `JS_DefineProperty`. Returns 1 if the property is
/// defined, 0 if not, or -1 after throwing.
// SPEC: https://webidl.spec.whatwg.org/#legacy-platform-object-defineownproperty for an interface
// without a setter.
int DefineUnlessIndex(JSContext* context, JSValueConst object, JSAtom property, JSValueConst value,
                      JSValueConst getter, JSValueConst setter, int flags) {
  std::uint32_t index = 0;
  const int status = ToIndex(context, property, index);
  if (status != 0) {
    return status < 0 ? -1 : RefuseProperty(context, property, flags);
  }
  return JS_DefineProperty(context, object, property, value, getter, setter,
                           flags | JS_PROP_NO_EXOTIC);
}

constexpr std::array kElementMembers = {
    WritableProperty<&GetClassList, &SetClassList>("classList"),
};

constexpr std::array kTokenListMembers = {
    Property<&TokenCount>("length"),     WritableProperty<&GetText, &SetText>("value"),
    Method<&AddTokens, 0>("add"),        Method<&ContainsToken, 1>("contains"),
    Method<&GetText, 0>("toString"),     Method<&RemoveTokens, 0>("remove"),
    Method<&ReplaceToken, 2>("replace"), Method<&SupportsToken, 1>("supports"),
    Method<&ToggleToken, 1>("toggle"),   Method<&TokenAt, 1>("item"),
};

}  // namespace

void AddTokenListFunctions(ClassBuilder& builder, JSValueConst element) {
  JSContext* const context = builder.context();
  DomObjects& objects = DomObjects::Of(context);
  const JSValue list = builder.addClass("DOMTokenList", JS_NULL);
  builder.addMembers(element, kElementMembers);
  builder.addMembers(list, kTokenListMembers);
  objects.setViewPrototype(context, ElementView::ClassList, JS_DupValue(context, list));
  objects.setViewPrototype(context, ElementView::RelList, list);
}

JSClassExoticMethods& TokenListIndexes() {
  static JSClassExoticMethods methods = {
      .get_own_property = &GetIndexedToken,
      .get_own_property_names = &ListIndexes,
      .delete_property = &DeleteIndexedToken,
      .define_own_property = &DefineUnlessIndex,
  };
  return methods;
}

}  // namespace donner::script
