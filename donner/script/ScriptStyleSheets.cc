#include "donner/script/ScriptStyleSheets.h"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace donner::script {

namespace {

/// Frees and marks the values of an object that has a `T` in the memory of the engine.
template <typename T>
struct ObjectClass {
  static void Finalize(JSRuntime* runtime, JSValueConst value) {
    JSClassID classId = 0;
    if (auto* object = static_cast<T*>(JS_GetAnyOpaque(value, &classId))) {
      ForEachValue(*object, [runtime](JSValue owned) { JS_FreeValueRT(runtime, owned); });
      FreeMemory(runtime, *object);
      js_free_rt(runtime, object);
    }
  }

  static void Mark(JSRuntime* runtime, JSValueConst value, JS_MarkFunc* mark) {
    JSClassID classId = 0;
    if (const auto* object = static_cast<const T*>(JS_GetAnyOpaque(value, &classId))) {
      ForEachValue(*object, [&](JSValueConst owned) { JS_MarkValue(runtime, owned, mark); });
    }
  }

  static bool Register(JSRuntime* runtime, const char* name, JSClassID& classId) {
    const JSClassDef definition = {.class_name = name, .finalizer = &Finalize, .gc_mark = &Mark};
    JS_NewClassID(runtime, &classId);
    return JS_NewClass(runtime, classId, &definition) == 0;
  }

private:
  static void ForEachValue(const ScriptSheet& sheet, const auto& visit) {
    visit(sheet.ownerNode);
    visit(sheet.ownerRule);
    visit(sheet.ruleList);
    for (const JSValue& rule : std::span(sheet.rules, sheet.ruleCount)) {
      visit(rule);
    }
  }

  static void ForEachValue(const ScriptRule& rule, const auto& visit) {
    visit(rule.sheet);
    visit(rule.style);
    visit(rule.imported);
  }

  static void ForEachValue(const ScriptRuleStyle& style, const auto& visit) { visit(style.rule); }

  static void FreeMemory(JSRuntime* runtime, const ScriptSheet& sheet) {
    js_free_rt(runtime, sheet.rules);
  }
  static void FreeMemory(JSRuntime* runtime, const ScriptRule& rule) {
    js_free_rt(runtime, rule.text);
  }
  static void FreeMemory(JSRuntime* /*runtime*/, const ScriptRuleStyle& /*style*/) {}
};

}  // namespace

ScriptStyleSheets::ScriptStyleSheets() {
  prototypes_.fill(JS_UNDEFINED);
}

bool ScriptStyleSheets::start(JSContext* context) {
  JSRuntime* const runtime = JS_GetRuntime(context);
  return ObjectClass<ScriptSheet>::Register(runtime, "CSSStyleSheet", sheetClass_) &&
         ObjectClass<ScriptRule>::Register(runtime, "CSSRule", ruleClass_) &&
         ObjectClass<ScriptRuleStyle>::Register(runtime, "CSSStyleDeclaration", styleClass_);
}

JSValueConst ScriptStyleSheets::ruleOfStyle(JSValueConst value) const {
  const auto* style = static_cast<const ScriptRuleStyle*>(JS_GetOpaque(value, styleClass_));
  return style != nullptr ? style->rule : JS_UNDEFINED;
}

template <typename T>
JSValue ScriptStyleSheets::create(JSContext* context, Prototype kind, JSClassID classId) const {
  const JSValue object = JS_NewObjectProtoClass(context, prototype(kind), classId);
  if (JS_IsException(object)) {
    return object;
  }
  void* const memory = js_malloc(context, sizeof(T));
  if (memory == nullptr) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  JS_SetOpaque(object, std::construct_at(static_cast<T*>(memory)));
  return object;
}

JSValue ScriptStyleSheets::createSheet(JSContext* context) const {
  return create<ScriptSheet>(context, Prototype::Sheet, sheetClass_);
}

JSValue ScriptStyleSheets::createRule(JSContext* context, const StyleSheetRule& rule) const {
  Prototype kind = Prototype::Rule;
  if (rule.type() == StyleSheetRule::Type::Style) {
    kind = Prototype::StyleRule;
  } else if (rule.type() == StyleSheetRule::Type::Import) {
    kind = Prototype::ImportRule;
  }
  const JSValue object = create<ScriptRule>(context, kind, ruleClass_);
  if (JS_IsException(object)) {
    return object;
  }
  ScriptRule& created = *this->rule(object);
  created.order = rule.order();
  const std::string text = rule.toText();
  created.text = js_strndup(context, text.data(), text.size());
  if (created.text == nullptr) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  return object;
}

JSValue ScriptStyleSheets::style(JSContext* context, JSValueConst ruleObject) const {
  ScriptRule& owner = *rule(ruleObject);
  if (JS_IsUndefined(owner.style)) {
    const JSValue object = create<ScriptRuleStyle>(context, Prototype::RuleStyle, styleClass_);
    if (JS_IsException(object)) {
      return object;
    }
    static_cast<ScriptRuleStyle*>(JS_GetOpaque(object, styleClass_))->rule =
        JS_DupValue(context, ruleObject);
    owner.style = object;
  }
  return JS_DupValue(context, owner.style);
}

bool ScriptStyleSheets::ReserveRules(JSContext* context, ScriptSheet& sheet, std::size_t count) {
  if (count <= sheet.ruleCount) {
    return true;
  }
  void* const memory = js_realloc(context, sheet.rules, count * sizeof(JSValue));
  if (memory == nullptr) {
    return false;
  }
  sheet.rules = static_cast<JSValue*>(memory);
  return true;
}

bool ScriptStyleSheets::setRules(JSContext* context, JSValueConst sheetObject,
                                 std::span<const JSValueConst> rules) const {
  ScriptSheet& target = *sheet(sheetObject);
  const std::vector<JSValue> old(target.rules, target.rules + target.ruleCount);
  for (const JSValue& object : old) {
    JS_FreeValue(context, std::exchange(rule(object)->sheet, JS_NULL));
  }
  target.ruleCount = static_cast<std::uint32_t>(rules.size());
  for (std::size_t i = 0; i < rules.size(); ++i) {
    target.rules[i] = JS_DupValue(context, rules[i]);
    rule(rules[i])->sheet = JS_DupValue(context, sheetObject);
  }
  // INVARIANT: Free the old rules last, because the new ones can be the same objects.
  for (const JSValue& object : old) {
    JS_FreeValue(context, object);
  }

  if (JS_IsUndefined(target.ruleList)) {
    const JSValue list = createList(context, Prototype::RuleList, {});
    if (JS_IsException(list)) {
      return false;
    }
    target.ruleList = list;
  }
  // INVARIANT: The script can have frozen the array. That must not keep the sheet from changing.
  if (JS_SetLength(context, target.ruleList, 0) < 0) {
    JS_FreeValue(context, JS_GetException(context));
    return true;
  }
  for (std::uint32_t i = 0; i < target.ruleCount; ++i) {
    if (JS_DefinePropertyValueUint32(context, target.ruleList, i,
                                     JS_DupValue(context, target.rules[i]), JS_PROP_C_W_E) < 0) {
      return false;
    }
  }
  return true;
}

JSValue ScriptStyleSheets::createList(JSContext* context, Prototype kind,
                                      std::span<const JSValue> values) const {
  const JSValue array = JS_NewArrayFrom(context, static_cast<int>(values.size()), values.data());
  if (!JS_IsException(array) && JS_SetPrototype(context, array, prototype(kind)) < 0) {
    JS_FreeValue(context, array);
    return JS_EXCEPTION;
  }
  return array;
}

}  // namespace donner::script
