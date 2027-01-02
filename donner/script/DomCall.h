#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/DomObjects.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "quickjs.h"

namespace donner::script {

/// Replace the parts of \p text that are not valid UTF-8 because the script used half of a
/// surrogate pair, as WebIDL does for `USVString`.
void ReplaceLoneSurrogates(std::string& text);

/// Namespace of the attributes that declare namespaces.
inline constexpr std::string_view kXmlnsNamespaceUri = "http://www.w3.org/2000/xmlns/";

/// Get the namespace that \p prefix has on \p element, or an empty string if it is not declared.
std::string NamespaceOf(const svg::SVGElement& element, std::string_view prefix);

/**
 * One call of a function that is written in C++ by a script.
 *
 * Functions convert all arguments first. That can run code of the script, which can change the
 * document.
 */
class DomCall {
public:
  /// Function that a script can call. Returns a value that the caller owns, or an exception.
  using Function = JSValue (*)(DomCall& call);

  /**
   * Call \p kFunction from the engine and check the limits before and after it. Throws if there are
   * fewer than \p kRequired arguments.
   *
   * @param context Context of the engine.
   * @param self Value of `this`.
   * @param argc Number of arguments.
   * @param argv Arguments.
   */
  template <Function kFunction, int kRequired = 0>
  static JSValue Invoke(JSContext* context, JSValueConst self, int argc, JSValueConst* argv) {
    return argc < kRequired
               ? ThrowMissingArguments(context, kRequired, argc)
               : Run(kFunction, context, self, {argv, static_cast<std::size_t>(argc)}, 0);
  }

  /// Same as \ref Invoke, for a C++ function that several functions of the script share. \p index
  /// tells which one it is, and \ref functionIndex returns it.
  template <Function kFunction>
  static JSValue InvokeIndexed(JSContext* context, JSValueConst self, int argc, JSValueConst* argv,
                               int index) {
    return Run(kFunction, context, self, {argv, static_cast<std::size_t>(argc)}, index);
  }

  /// Give back the memory of the converted arguments.
  ~DomCall() { objects_.releaseArgumentBytes(argumentBytes_); }

  DomCall(const DomCall&) = delete;
  DomCall& operator=(const DomCall&) = delete;

  /// Context of the engine.
  JSContext* context() const { return context_; }
  /// Objects of the elements.
  DomObjects& objects() const { return objects_; }
  /// The document.
  svg::SVGDocument& document() { return document_; }
  /// Value of `this`.
  JSValueConst self() const { return self_; }
  /// Number that the function got in \ref InvokeIndexed.
  int functionIndex() const { return functionIndex_; }
  /// Number of arguments.
  std::size_t argumentCount() const { return arguments_.size(); }

  /// Get an argument, or `undefined` if the script gave fewer.
  JSValueConst argument(std::size_t index) const {
    return index < arguments_.size() ? arguments_[index] : JS_UNDEFINED;
  }

  /// Get the second argument of a function that turns something on or off, if the script gave it.
  std::optional<bool> forceArgument() const {
    const JSValueConst value = argument(1);
    return JS_IsUndefined(value) ? std::nullopt
                                 : std::make_optional(JS_ToBool(context_, value) != 0);
  }

  /// Get the element that the function was called on. If there is none, throws and returns nothing.
  std::optional<svg::SVGElement> thisElement();

  /// Get the element of the view that the function was called on. If it is not such a view, throws
  /// and returns nothing.
  std::optional<svg::SVGElement> thisView(ElementView view);

  /// Check that the function was called on the object of the document. If not, throws.
  bool isThisDocument();

  /// Convert an argument to a string. If that fails, or if the arguments of all running calls take
  /// too much memory, throws and returns nothing.
  std::optional<std::string> text(std::size_t index);

  /**
   * Count text that the call copies from its arguments. \ref text does this itself.
   *
   * @param bytes Length of the text.
   * @return False after throwing because the copies of all running calls take too much memory.
   */
  bool reserveCopy(std::size_t bytes);

  /// Same as \ref text, but `null` and `undefined` become an empty string.
  std::optional<std::string> textOrEmpty(std::size_t index);

  /// Same as \ref text, but `null` becomes an empty string.
  std::optional<std::string> textOrEmptyForNull(std::size_t index);

  /// Convert an argument to a number. If it is not finite, or too large for the type `float` of the
  /// SVG interfaces, throws and returns nothing.
  std::optional<double> number(std::size_t index);

  /// Get an argument that has to be an element. If it is not, throws and returns nothing.
  std::optional<svg::SVGElement> element(std::size_t index);

  /**
   * Get an argument that can be an element, `null` or `undefined`.
   *
   * @param index Index of the argument.
   * @param[out] result The element, if there is one.
   * @return False after throwing because the argument is something else.
   */
  bool optionalElement(std::size_t index, std::optional<svg::SVGElement>& result);

  /**
   * Count text that is about to be written to the document.
   *
   * @param bytes Length of the names, values and texts.
   * @param attributes Number of attributes, if there are any.
   * @return False if it is too much. The function has to return \ref limitReached then.
   */
  bool countWritten(std::size_t bytes, std::size_t attributes = 0) {
    return objects_.engine().countWritten(bytes) &&
           objects_.reserveText(context_, document_, bytes, attributes);
  }

  /**
   * Get the name of the attribute with a namespace and a local name. Finds nothing if the script
   * reaches a limit.
   *
   * @param element Element with the attribute.
   * @param uri Namespace, or an empty string for none.
   * @param localName Name without a prefix.
   */
  std::optional<xml::XMLQualifiedName> findAttribute(const svg::SVGElement& element,
                                                     std::string_view uri,
                                                     std::string_view localName) const;

  /// Get the name of the attribute with the reference of \p element: `href`, or `xlink:href` with
  /// any prefix if the element has only that.
  xml::XMLQualifiedName hrefAttribute(const svg::SVGElement& element) const;

  /// Count and set an attribute. Returns the result of the function.
  JSValue writeAttribute(svg::SVGElement& element, const xml::XMLQualifiedNameRef& name,
                         std::string_view value);

  /// Remove an attribute, if the element has it.
  void removeAttribute(svg::SVGElement& element, const xml::XMLQualifiedNameRef& name);

  /// Result of a function that stopped at a limit.
  static JSValue limitReached() { return JS_UNDEFINED; }

  /// Throw \p error.
  JSValue fail(const DomError& error);

  /// Convert text to a result.
  JSValue result(std::string_view text);
  /// Convert text to a result, or `null` if there is none.
  JSValue result(const std::optional<RcString>& text);
  /// Convert a truth value to a result.
  JSValue result(bool value) { return JS_NewBool(context_, value); }
  /// Convert an element to a result, or `null` if there is none.
  JSValue result(const std::optional<svg::SVGElement>& element);
  /// Convert elements to an array.
  JSValue result(const std::vector<svg::SVGElement>& elements);
  /// Convert strings to an array.
  JSValue result(const std::vector<RcString>& strings);
  /// Convert the result of a change, which is nothing or an error.
  JSValue result(const Expected<void, DomError>& change);

  /// Convert a value or an error to a result.
  template <typename T>
  JSValue result(const Expected<T, DomError>& value) {
    return value.has_value() ? result(value.value()) : fail(value.error());
  }

private:
  DomCall(JSContext* context, DomObjects& objects, svg::SVGDocument document, JSValueConst self,
          std::span<JSValueConst> arguments, int functionIndex)
      : context_(context),
        objects_(objects),
        document_(std::move(document)),
        self_(self),
        arguments_(arguments),
        functionIndex_(functionIndex) {}

  static JSValue ThrowMissingArguments(JSContext* context, int required, int present);
  static JSValue Run(Function function, JSContext* context, JSValueConst self,
                     std::span<JSValueConst> arguments, int functionIndex);

  JSContext* context_;
  DomObjects& objects_;
  svg::SVGDocument document_;
  JSValueConst self_;
  std::span<JSValueConst> arguments_;
  int functionIndex_;
  std::size_t argumentBytes_ = 0;
};

}  // namespace donner::script
