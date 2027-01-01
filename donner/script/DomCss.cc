#include "donner/script/DomCss.h"

#include <array>
#include <optional>
#include <string>

#include "donner/script/DomCall.h"
#include "donner/script/InlineStyle.h"

namespace donner::script {

namespace {

/// Whether Donner supports a condition, or a property with a value.
JSValue Supports(DomCall& call) {
  const std::optional<std::string> text = call.text(0);
  if (!text) {
    return JS_EXCEPTION;
  }
  // SPEC: https://webidl.spec.whatwg.org/#dfn-overload-resolution-algorithm: the number of
  // arguments decides, also if the second one is `undefined`.
  if (call.argumentCount() < 2) {
    return call.result(SupportsCondition(*text));
  }
  const std::optional<std::string> value = call.text(1);
  return value ? call.result(SupportsProperty(*text, *value)) : JS_EXCEPTION;
}

constexpr std::array kCssMembers = {Method<&Supports, 1>("supports")};

}  // namespace

void AddCssFunctions(ClassBuilder& builder) {
  builder.addNamespace("CSS", kCssMembers);
}

}  // namespace donner::script
