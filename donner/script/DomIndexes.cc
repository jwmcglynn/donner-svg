#include "donner/script/DomIndexes.h"

#include <algorithm>
#include <cstddef>
#include <limits>

namespace donner::script {

namespace {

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
 * Refuse to define a property. Only the engine can tell whether the running code is in strict mode,
 * where a refused assignment throws. So this defines the property on an object that cannot have new
 * ones.
 *
 * @param context Context of the engine.
 * @param property Name of the property.
 * @param flags Flags of the engine, which tell whether to throw.
 * @return 0, or -1 after throwing.
 */
int RefuseProperty(JSContext* context, JSAtom property, int flags) {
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

}  // namespace

namespace details {

int GetIndexProperty(JSContext* context, JSPropertyDescriptor* descriptor, JSValueConst object,
                     JSAtom property, JSCFunction* itemAt) {
  std::uint32_t index = 0;
  if (const int status = ToIndex(context, property, index); status != 1) {
    return status;
  }
  JSValue argument = JS_NewUint32(context, index);
  const JSValue item = itemAt(context, object, 1, &argument);
  if (JS_IsException(item) || JS_IsNull(item)) {
    return JS_IsException(item) ? -1 : 0;
  }
  if (descriptor == nullptr) {
    JS_FreeValue(context, item);
    return 1;
  }
  *descriptor = {
      .flags = JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE,
      .value = item,
      .getter = JS_UNDEFINED,
      .setter = JS_UNDEFINED,
  };
  return 1;
}

int ListIndexProperties(JSContext* context, JSPropertyEnum** names, std::uint32_t* count,
                        JSValueConst object, JSCFunction* itemCount) {
  const JSValue length = itemCount(context, object, 0, nullptr);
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

int DeleteIndexProperty(JSContext* context, JSValueConst object, JSAtom property,
                        JSCFunction* itemAt) {
  const int exists = GetIndexProperty(context, nullptr, object, property, itemAt);
  return exists < 0 ? -1 : 1 - exists;
}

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

}  // namespace details

}  // namespace donner::script
