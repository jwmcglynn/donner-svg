#include "donner/script/DomUrl.h"

#include <array>
#include <optional>
#include <string>

#include "donner/base/parser/Url.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/script/DomUrlParts.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

namespace {

/// The URL of an object of the class `URL`.
class ObjectUrl {
public:
  static std::optional<ObjectUrl> Of(DomCall& call) {
    if (!call.objects().urls().find(call.self())) {
      JS_ThrowTypeError(call.context(), "Illegal invocation");
      return std::nullopt;
    }
    return ObjectUrl(call.self());
  }

  std::optional<parser::Url> read(DomCall& call) const {
    return parser::Url::Parse(call.objects().urls().find(object_).value());
  }

  JSValue write(DomCall& call, const parser::Url& url) {
    return call.objects().urls().set(call.context(), object_, url.href());
  }

private:
  explicit ObjectUrl(JSValueConst object) : object_(object) {}

  JSValueConst object_;
};

JSValue ThrowInvalidUrl(DomCall& call) {
  return JS_ThrowTypeError(call.context(), "Invalid URL");
}

/**
 * Parse the arguments of a function, which are a URL and optionally the one to which it is
 * relative.
 *
 * @param call The call.
 * @param[out] url The URL, or `std::nullopt` if an argument is not valid.
 * @return False after throwing because an argument has no text.
 */
// SPEC: https://url.spec.whatwg.org/#api-url-parser
bool ParseArguments(DomCall& call, std::optional<parser::Url>& url) {
  const bool hasBase = !JS_IsUndefined(call.argument(1));
  const std::optional<std::string> text = call.text(0);
  const std::optional<std::string> baseText = text && hasBase ? call.text(1) : std::nullopt;
  if (!text || (hasBase && !baseText)) {
    return false;
  }
  const std::optional<parser::Url> base = hasBase ? parser::Url::Parse(*baseText) : std::nullopt;
  url = hasBase && !base ? std::nullopt : parser::Url::Parse(*text, base ? &*base : nullptr);
  return true;
}

/// Create an object. Takes ownership of \p prototype, which can be an exception.
JSValue CreateUrl(DomCall& call, JSValue prototype, const parser::Url& url) {
  if (JS_IsException(prototype)) {
    return prototype;
  }
  const JSValue object = call.objects().urls().create(call.context(), prototype, url.href());
  JS_FreeValue(call.context(), prototype);
  return object;
}

/// Constructor of the class. `this` is the class to create.
JSValue ConstructUrl(DomCall& call) {
  if (call.argumentCount() == 0) {
    return JS_ThrowTypeError(call.context(), "1 argument required, but only 0 present");
  }
  std::optional<parser::Url> url;
  if (!ParseArguments(call, url)) {
    return JS_EXCEPTION;
  }
  if (!url) {
    return ThrowInvalidUrl(call);
  }
  // SPEC: https://webidl.spec.whatwg.org/#internally-create-a-new-object-implementing-the-interface
  JSValue prototype = JS_GetPropertyStr(call.context(), call.self(), "prototype");
  if (!JS_IsObject(prototype) && !JS_IsException(prototype)) {
    JS_FreeValue(call.context(), prototype);
    prototype = call.objects().urls().prototype(call.context());
  }
  return CreateUrl(call, prototype, *url);
}

JSValue ParseUrl(DomCall& call) {
  std::optional<parser::Url> url;
  if (!ParseArguments(call, url)) {
    return JS_EXCEPTION;
  }
  return url ? CreateUrl(call, call.objects().urls().prototype(call.context()), *url) : JS_NULL;
}

JSValue CanParseUrl(DomCall& call) {
  std::optional<parser::Url> url;
  return ParseArguments(call, url) ? call.result(url.has_value()) : JS_EXCEPTION;
}

JSValue SetHref(DomCall& call) {
  std::optional<ObjectUrl> object = ObjectUrl::Of(call);
  const std::optional<std::string> value = object ? call.text(0) : std::nullopt;
  if (!value) {
    return JS_EXCEPTION;
  }
  const std::optional<parser::Url> url = parser::Url::Parse(*value);
  return url ? object->write(call, *url) : ThrowInvalidUrl(call);
}

constexpr DomCall::Function kGetHref = &GetUrlPart<ObjectUrl, &parser::Url::href>;

constexpr std::array kUrlMembers = {
    WritableProperty<kGetHref, &SetHref>("href"),
    Method<kGetHref, 0>("toJSON"),
    Method<kGetHref, 0>("toString"),
};

constexpr std::array kStaticMembers = {
    Method<&CanParseUrl, 1>("canParse"),
    Method<&ParseUrl, 1>("parse"),
};

}  // namespace

void AddUrlFunctions(ClassBuilder& builder) {
  JSContext* const context = builder.context();
  const JSValue prototype =
      builder.addClass("URL", JS_NULL, &DomCall::InvokeIndexed<&ConstructUrl>, 0);
  builder.addMembers(prototype, kUrlMembers);
  builder.addMembers(prototype, kUrlPartMembers<ObjectUrl>);
  const JSValue constructor = JS_GetPropertyStr(context, prototype, "constructor");
  builder.addMembers(constructor, kStaticMembers);
  JS_FreeValue(context, constructor);
  DomObjects::Of(context).urls().setPrototype(context, prototype);
}

}  // namespace donner::script
