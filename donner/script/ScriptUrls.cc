#include "donner/script/ScriptUrls.h"

namespace donner::script {

bool ScriptUrls::start(JSContext* context) {
  JSRuntime* const runtime = JS_GetRuntime(context);
  static constexpr JSClassDef kClass = {
      .class_name = "URL",
      .finalizer = &ScriptUrls::Finalize,
  };
  JS_NewClassID(runtime, &class_);
  return JS_NewClass(runtime, class_, &kClass) == 0;
}

JSValue ScriptUrls::create(JSContext* context, JSValueConst prototype,
                           std::string_view href) const {
  const JSValue object = JS_NewObjectProtoClass(context, prototype, class_);
  if (JS_IsException(object) || !JS_IsException(set(context, object, href))) {
    return object;
  }
  JS_FreeValue(context, object);
  return JS_EXCEPTION;
}

std::optional<std::string_view> ScriptUrls::find(JSValueConst value) const {
  const auto* text = static_cast<const char*>(JS_GetOpaque(value, class_));
  return text != nullptr ? std::make_optional<std::string_view>(text) : std::nullopt;
}

JSValue ScriptUrls::set(JSContext* context, JSValueConst object, std::string_view href) const {
  char* const text = js_strndup(context, href.data(), href.size());
  if (text == nullptr) {
    return JS_EXCEPTION;
  }
  js_free(context, JS_GetOpaque(object, class_));
  JS_SetOpaque(object, text);
  return JS_UNDEFINED;
}

void ScriptUrls::Finalize(JSRuntime* runtime, JSValueConst value) {
  JSClassID classId = 0;
  js_free_rt(runtime, JS_GetAnyOpaque(value, &classId));
}

}  // namespace donner::script
