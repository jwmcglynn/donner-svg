#include "donner/script/ClassBuilder.h"

namespace donner::script {

namespace {

JSValue ThrowIllegalConstructor(JSContext* context, JSValueConst, int, JSValueConst*) {
  return JS_ThrowTypeError(context, "Illegal constructor");
}

}  // namespace

ClassBuilder::ClassBuilder(JSContext* context)
    : context_(context), global_(JS_GetGlobalObject(context)) {}

ClassBuilder::~ClassBuilder() {
  JS_FreeValue(context_, global_);
}

JSValue ClassBuilder::addClass(const char* name, JSValueConst parent) {
  return addClassWithConstructor(name, parent,
                                 JS_NewCFunction2(context_, &ThrowIllegalConstructor, name, 0,
                                                  JS_CFUNC_constructor_or_func, 0));
}

JSValue ClassBuilder::addClass(const char* name, JSValueConst parent, JSCFunctionMagic* constructor,
                               int index) {
  const JSCFunctionType function = {.constructor_magic = constructor};
  return addClassWithConstructor(
      name, parent,
      JS_NewCFunction2(context_, function.generic, name, 1, JS_CFUNC_constructor_magic, index));
}

JSValue ClassBuilder::addClassWithConstructor(const char* name, JSValueConst parent,
                                              JSValue constructor) {
  const JSValue prototype =
      JS_IsNull(parent) ? JS_NewObject(context_) : JS_NewObjectProto(context_, parent);
  if (JS_IsException(prototype) || JS_IsException(constructor)) {
    succeeded_ = false;
    JS_FreeValue(context_, constructor);
    return prototype;
  }
  check(JS_SetConstructor(context_, constructor, prototype));
  check(JS_DefinePropertyValueStr(context_, global_, name, constructor,
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE));
  return prototype;
}

void ClassBuilder::addMembers(JSValueConst prototype, std::span<const Member> members) {
  for (const Member& member : members) {
    if (!succeeded_) {
      return;
    }
    if (member.isProperty) {
      addProperty(
          prototype, member.name, JS_NewCFunction(context_, member.function, member.name, 0),
          member.setter != nullptr ? JS_NewCFunction(context_, member.setter, member.name, 1)
                                   : JS_UNDEFINED);
    } else {
      check(JS_DefinePropertyValueStr(
          context_, prototype, member.name,
          JS_NewCFunction(context_, member.function, member.name, member.length), JS_PROP_C_W_E));
    }
  }
}

void ClassBuilder::addProperty(JSValueConst prototype, const char* name, JSValue getter,
                               JSValue setter) {
  if (JS_IsException(getter) || JS_IsException(setter)) {
    succeeded_ = false;
    JS_FreeValue(context_, getter);
    JS_FreeValue(context_, setter);
    return;
  }
  const JSAtom atom = JS_NewAtom(context_, name);
  check(JS_DefinePropertyGetSet(context_, prototype, atom, getter, setter,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE));
  JS_FreeAtom(context_, atom);
}

void ClassBuilder::addConstant(JSValueConst prototype, const char* name, int value) {
  const JSValue constructor = JS_GetPropertyStr(context_, prototype, "constructor");
  for (const JSValueConst object : {prototype, static_cast<JSValueConst>(constructor)}) {
    check(JS_DefinePropertyValueStr(context_, object, name, JS_NewInt32(context_, value),
                                    JS_PROP_ENUMERABLE));
  }
  JS_FreeValue(context_, constructor);
}

void ClassBuilder::addNamespace(const char* name, std::span<const Member> functions) {
  const JSValue object = JS_NewObject(context_);
  if (JS_IsException(object)) {
    succeeded_ = false;
    return;
  }
  addMembers(object, functions);
  // SPEC: https://webidl.spec.whatwg.org/#define-the-global-property-references
  check(JS_DefinePropertyValueStr(context_, global_, name, object,
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE));
}

void ClassBuilder::addGlobal(const char* name, JSValue value) {
  check(JS_DefinePropertyValueStr(context_, global_, name, value, JS_PROP_ENUMERABLE));
}

void ClassBuilder::addGlobalAlias(const char* sourceName, const char* aliasName) {
  if (!succeeded_) {
    return;
  }
  const JSValue ctor = JS_GetPropertyStr(context_, global_, sourceName);
  if (JS_IsException(ctor)) {
    succeeded_ = false;
    return;
  }
  check(JS_DefinePropertyValueStr(context_, global_, aliasName, ctor,
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE));
}

void ClassBuilder::addStaticMethod(const char* className, const char* methodName,
                                   JSCFunction* function, int length) {
  if (!succeeded_) {
    return;
  }
  const JSValue ctor = JS_GetPropertyStr(context_, global_, className);
  if (JS_IsException(ctor)) {
    succeeded_ = false;
    return;
  }
  check(JS_DefinePropertyValueStr(context_, ctor, methodName,
                                  JS_NewCFunction(context_, function, methodName, length),
                                  JS_PROP_C_W_E));
  JS_FreeValue(context_, ctor);
}

}  // namespace donner::script
