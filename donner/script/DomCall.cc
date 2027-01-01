#include "donner/script/DomCall.h"

#include <cmath>
#include <limits>
#include <utility>

#ifdef __EMSCRIPTEN__
#include "donner/script/QuickJsCallStack.h"
#endif

namespace donner::script {

namespace {

/// Throw an error that the script cannot catch.
JSValue ThrowLimit(JSContext* context) {
  JS_ThrowInternalError(context, "The scripts reached a limit");
  const JSValue error = JS_GetException(context);
  JS_SetUncatchableError(context, error);
  return JS_Throw(context, error);
}

template <typename T>
JSValue MakeArray(JSContext* context, const std::vector<T>& items, const auto& convert) {
  const JSValue array = JS_NewArray(context);
  if (JS_IsException(array)) {
    return array;
  }
  for (std::size_t i = 0; i < items.size(); ++i) {
    const JSValue item = convert(items[i]);
    if (JS_IsException(item) ||
        JS_DefinePropertyValueUint32(context, array, static_cast<std::uint32_t>(i), item,
                                     JS_PROP_C_W_E) < 0) {
      JS_FreeValue(context, array);
      return JS_EXCEPTION;
    }
  }
  return array;
}

}  // namespace

std::string NamespaceOf(const svg::SVGElement& element, std::string_view prefix) {
  return std::string(std::string_view(element.lookupNamespaceUri(prefix).value_or(RcString())));
}

void ReplaceLoneSurrogates(std::string& text) {
  // SPEC: The Unicode Standard, table 3-7: valid UTF-8 never has a byte from A0 to BF after ED.
  // The engine writes half of a surrogate pair that way, with three bytes.
  for (std::size_t i = 0; i + 2 < text.size(); ++i) {
    if (static_cast<unsigned char>(text[i]) == 0xED &&
        static_cast<unsigned char>(text[i + 1]) >= 0xA0) {
      text.replace(i, 3, "\xEF\xBF\xBD");
      i += 2;
    }
  }
}

JSValue DomCall::ThrowMissingArguments(JSContext* context, int required, int present) {
  return JS_ThrowTypeError(context, "%d arguments required, but only %d present", required,
                           present);
}

JSValue DomCall::Run(Function function, JSContext* context, JSValueConst self,
                     std::span<JSValueConst> arguments, int functionIndex) {
#ifdef __EMSCRIPTEN__
  // INVARIANT: The function can call the script again, so it must not start without enough stack.
  const ScopedDonnerCall countedCall(context);
  if (!countedCall) {
    return JS_EXCEPTION;
  }
#endif
  DomObjects& objects = DomObjects::Of(context);
  if (!objects.engine().checkLimits()) {
    return ThrowLimit(context);
  }
  std::optional<svg::SVGDocument> document = objects.document();
  if (!document) {
    return JS_ThrowTypeError(context, "The document was deleted");
  }
  DomCall call(context, objects, *std::move(document), self, arguments, functionIndex);
  const JSValue result = function(call);
  if (!objects.engine().checkLimits()) {
    JS_FreeValue(context, result);
    return ThrowLimit(context);
  }
  return result;
}

std::optional<svg::SVGElement> DomCall::thisElement() {
  std::optional<svg::SVGElement> element = objects_.element(document_, self_);
  if (!element) {
    JS_ThrowTypeError(context_, "Illegal invocation");
  }
  return element;
}

std::optional<svg::SVGElement> DomCall::thisView(ElementView view) {
  std::optional<svg::SVGElement> element = objects_.viewElement(document_, self_, view);
  if (!element) {
    JS_ThrowTypeError(context_, "Illegal invocation");
  }
  return element;
}

bool DomCall::isThisDocument() {
  if (objects_.isDocumentObject(context_, self_)) {
    return true;
  }
  JS_ThrowTypeError(context_, "Illegal invocation");
  return false;
}

std::optional<std::string> DomCall::text(std::size_t index) {
  std::size_t length = 0;
  const char* const characters = JS_ToCStringLen(context_, &length, argument(index));
  if (characters == nullptr) {
    return std::nullopt;
  }
  // INVARIANT: Count the text before copying it. The memory limit of the engine does not include
  // the copy, and a script can pass one long string many times, also in calls inside of calls.
  if (!reserveCopy(length + sizeof(std::string))) {
    JS_FreeCString(context_, characters);
    return std::nullopt;
  }
  std::string result(characters, length);
  JS_FreeCString(context_, characters);
  ReplaceLoneSurrogates(result);
  return result;
}

bool DomCall::reserveCopy(std::size_t bytes) {
  if (!objects_.reserveArgumentBytes(bytes)) {
    ThrowLimit(context_);
    return false;
  }
  argumentBytes_ += bytes;
  return true;
}

std::optional<std::string> DomCall::textOrEmpty(std::size_t index) {
  const JSValueConst value = argument(index);
  if (JS_IsNull(value) || JS_IsUndefined(value)) {
    return std::string();
  }
  return text(index);
}

std::optional<std::string> DomCall::textOrEmptyForNull(std::size_t index) {
  return JS_IsNull(argument(index)) ? std::string() : text(index);
}

std::optional<double> DomCall::number(std::size_t index) {
  double result = 0.0;
  if (JS_ToFloat64(context_, &result, argument(index)) != 0) {
    return std::nullopt;
  }
  // SPEC: Web IDL, section 3.2.7, float: a number that is not finite as a `float` is an error.
  if (!(std::abs(result) <= std::numeric_limits<float>::max())) {
    JS_ThrowTypeError(context_, "Argument %d is not a finite number", static_cast<int>(index + 1));
    return std::nullopt;
  }
  return result;
}

std::optional<svg::SVGElement> DomCall::element(std::size_t index) {
  std::optional<svg::SVGElement> element = objects_.element(document_, argument(index));
  if (!element) {
    JS_ThrowTypeError(context_, "Argument %d is not an element", static_cast<int>(index + 1));
  }
  return element;
}

bool DomCall::optionalElement(std::size_t index, std::optional<svg::SVGElement>& result) {
  const JSValueConst value = argument(index);
  if (JS_IsNull(value) || JS_IsUndefined(value)) {
    result = std::nullopt;
    return true;
  }
  result = element(index);
  return result.has_value();
}

std::optional<xml::XMLQualifiedName> DomCall::findAttribute(const svg::SVGElement& element,
                                                            std::string_view uri,
                                                            std::string_view localName) const {
  for (const xml::XMLQualifiedNameRef& name : element.attributes()) {
    if (std::string_view(name.name) != localName) {
      continue;
    }
    // INVARIANT: The time to look up a prefix grows with the number of declarations.
    if (!objects_.engine().checkLimits()) {
      break;
    }
    const std::string_view prefix(name.namespacePrefix);
    // SPEC: Namespaces in XML 1.0, section 6.2: the default namespace does not apply to attributes.
    // Section 3: `xmlns` itself is in the namespace of the declarations.
    const std::string attributeUri = !prefix.empty()        ? NamespaceOf(element, prefix)
                                     : localName == "xmlns" ? std::string(kXmlnsNamespaceUri)
                                                            : std::string();
    if (attributeUri == uri) {
      return xml::XMLQualifiedName(name);
    }
  }
  return std::nullopt;
}

xml::XMLQualifiedName DomCall::hrefAttribute(const svg::SVGElement& element) const {
  const xml::XMLQualifiedName href("href");
  if (element.hasAttribute(href)) {
    return href;
  }
  return findAttribute(element, "http://www.w3.org/1999/xlink", "href").value_or(href);
}

JSValue DomCall::writeAttribute(svg::SVGElement& element, const xml::XMLQualifiedNameRef& name,
                                std::string_view value) {
  if (!countWritten(name.namespacePrefix.size() + name.name.size() + value.size(),
                    /*attributes=*/1)) {
    return limitReached();
  }
  const Expected<void, DomError> change = element.setAttribute(name, value);
  objects_.synchronizeLists(context_, element);
  return result(change);
}

void DomCall::removeAttribute(svg::SVGElement& element, const xml::XMLQualifiedNameRef& name) {
  element.removeAttribute(name);
  objects_.synchronizeLists(context_, element);
}

JSValue DomCall::fail(const DomError& error) {
  const std::string message(std::string_view(error.message));
  if (!IsDomException(error.type)) {
    return JS_ThrowTypeError(context_, "%s", message.c_str());
  }
  const std::string name(DomErrorName(error.type));
  return JS_ThrowDOMException(context_, name.c_str(), "%s", message.c_str());
}

JSValue DomCall::result(std::string_view text) {
  return JS_NewStringLen(context_, text.data(), text.size());
}

JSValue DomCall::result(const std::optional<RcString>& text) {
  return text ? result(std::string_view(*text)) : JS_NULL;
}

JSValue DomCall::result(const std::optional<svg::SVGElement>& element) {
  return element ? objects_.wrap(context_, *element) : JS_NULL;
}

JSValue DomCall::result(const std::vector<svg::SVGElement>& elements) {
  return MakeArray(context_, elements, [this](const svg::SVGElement& element) {
    return objects_.wrap(context_, element);
  });
}

JSValue DomCall::result(const std::vector<RcString>& strings) {
  return MakeArray(context_, strings,
                   [this](const RcString& text) { return result(std::string_view(text)); });
}

JSValue DomCall::result(const Expected<void, DomError>& change) {
  return change.has_value() ? JS_UNDEFINED : fail(change.error());
}

}  // namespace donner::script
