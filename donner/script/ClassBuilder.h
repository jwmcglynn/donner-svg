#pragma once
/// @file

#include <span>

#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/// A function or a property with functions.
struct Member {
  const char* name;
  JSCFunction* function;          ///< The function, or the getter of the property.
  int length = 0;                 ///< Number of arguments that the function needs.
  JSCFunction* setter = nullptr;  ///< Setter of the property, if it can be written.
  bool isProperty = false;        ///< Whether this is a property.
};

/// A function that needs at least \p kLength arguments.
template <DomCall::Function kFunction, int kLength>
constexpr Member Method(const char* name) {
  return {name, &DomCall::Invoke<kFunction, kLength>, kLength};
}

template <DomCall::Function kGetter>
constexpr Member Property(const char* name) {
  return {name, &DomCall::Invoke<kGetter>, 0, nullptr, true};
}

template <DomCall::Function kGetter, DomCall::Function kSetter>
constexpr Member WritableProperty(const char* name) {
  return {name, &DomCall::Invoke<kGetter>, 0, &DomCall::Invoke<kSetter>, true};
}

/// Creates the classes. Check \ref succeeded after the last one.
class ClassBuilder {
public:
  /// Constructor.
  explicit ClassBuilder(JSContext* context);

  /// Destructor.
  ~ClassBuilder();

  ClassBuilder(const ClassBuilder&) = delete;
  ClassBuilder& operator=(const ClassBuilder&) = delete;

  /// Context of the engine.
  JSContext* context() const { return context_; }

  /// Whether nothing failed.
  bool succeeded() const { return succeeded_; }

  /**
   * Create a class that scripts cannot construct, and make it global.
   *
   * @param name Name of the class.
   * @param parent Prototype of the parent class, or null.
   * @return The prototype, which the caller owns.
   */
  JSValue addClass(const char* name, JSValueConst parent);

  /**
   * Create a class that scripts can construct, and make it global.
   *
   * @param name Name of the class.
   * @param parent Prototype of the parent class, or null.
   * @param constructor Function that creates an object. Its `this` is the class to create, which
   *     can be derived from this one.
   * @param index Number that \p constructor gets.
   * @return The prototype, which the caller owns.
   */
  JSValue addClass(const char* name, JSValueConst parent, JSCFunctionMagic* constructor, int index);

  /// Add functions and properties to a prototype.
  void addMembers(JSValueConst prototype, std::span<const Member> members);

  /**
   * Add a property with functions. Takes ownership of the functions.
   *
   * @param prototype Prototype of the class.
   * @param name Name of the property.
   * @param getter Function that gets the value.
   * @param setter Function that sets the value, or `undefined`.
   */
  void addProperty(JSValueConst prototype, const char* name, JSValue getter, JSValue setter);

  /// Add a constant to a class, which scripts find on its constructor and on its objects.
  void addConstant(JSValueConst prototype, const char* name, int value);

  /// Create a global object that only holds functions, as Web IDL does for a namespace.
  void addNamespace(const char* name, std::span<const Member> functions);

  /// Add a global variable that scripts cannot replace. Takes ownership of \p value.
  void addGlobal(const char* name, JSValue value);

  /// Add a global constructor alias pointing to the exact same object as \p sourceName, with
  /// `{writable: true, enumerable: false, configurable: true}` descriptors matching \ref addClass.
  void addGlobalAlias(const char* sourceName, const char* aliasName);

  /// Add a static method on the global constructor named \p className.
  void addStaticMethod(const char* className, const char* methodName, JSCFunction* function,
                       int length);

private:
  JSValue addClassWithConstructor(const char* name, JSValueConst parent, JSValue constructor);
  void check(int result) { succeeded_ = succeeded_ && result >= 0; }

  JSContext* context_;
  JSValue global_;
  bool succeeded_ = true;
};

}  // namespace donner::script
