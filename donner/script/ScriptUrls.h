#pragma once
/// @file

#include <optional>
#include <string_view>

#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * The JavaScript objects of the class `URL`.
 *
 * An object stores only the text of its URL, in the memory of the engine, so that the engine's
 * memory limit counts it.
 */
class ScriptUrls {
public:
  /// Constructor. \ref start has to be called before all other functions.
  ScriptUrls() = default;

  ScriptUrls(const ScriptUrls&) = delete;
  ScriptUrls& operator=(const ScriptUrls&) = delete;

  /// Register the class of the objects. Returns whether there was enough memory.
  bool start(JSContext* context);

  /// Set the prototype of the objects. Takes ownership of \p prototype.
  void setPrototype(JSContext* context, JSValue prototype) const {
    JS_SetClassProto(context, class_, prototype);
  }

  /// Get the prototype of the objects. The caller owns the result.
  JSValue prototype(JSContext* context) const { return JS_GetClassProto(context, class_); }

  /**
   * Create an object.
   *
   * @param context Context of the engine.
   * @param prototype Prototype of the object.
   * @param href Text of a valid URL.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue create(JSContext* context, JSValueConst prototype, std::string_view href) const;

  /// Get the text of an object, or `std::nullopt` if \p value is something else. It is valid until
  /// the object changes or is freed.
  std::optional<std::string_view> find(JSValueConst value) const;

  /**
   * Change the text of an object.
   *
   * @param context Context of the engine.
   * @param object Result of \ref create.
   * @param href Text of a valid URL.
   * @return `undefined` or an exception.
   */
  JSValue set(JSContext* context, JSValueConst object, std::string_view href) const;

private:
  static void Finalize(JSRuntime* runtime, JSValueConst value);

  JSClassID class_ = 0;
};

}  // namespace donner::script
