#pragma once
/// @file

#include <array>
#include <cstdint>
#include <span>

#include "donner/script/QuickJsSymbols.h"
#include "donner/script/StyleSheetRules.h"
#include "quickjs.h"

namespace donner::script {

/// What the object of a `CSSRule` stores. It lives in the memory of the engine, so that the
/// engine's memory limit counts it.
struct ScriptRule {
  char* text = nullptr;              ///< Result of \ref StyleSheetRule::toText. Owned.
  StyleSheetRule::Order order = {};  ///< Where the rule can be in a sheet.
  JSValue sheet = JS_NULL;           ///< Sheet with the rule, or null if it was removed. Owned.
  JSValue style = JS_UNDEFINED;      ///< Value of `style`, if a script used it. Owned.
  JSValue imported = JS_UNDEFINED;   ///< Value of `styleSheet`, if a script used it. Owned.
};

/// What the object of a `CSSStyleSheet` stores. It lives in the memory of the engine.
struct ScriptSheet {
  /// The `<style>` element. Null for the sheet of an `@import` rule, and for a sheet that the
  /// element does not use any more. Owned.
  JSValue ownerNode = JS_NULL;
  JSValue ownerRule = JS_NULL;  ///< The `@import` rule, or null. Owned.
  /// Value of `cssRules`. A script can change this array, so \ref rules does not depend on it.
  /// Owned.
  JSValue ruleList = JS_UNDEFINED;
  JSValue* rules = nullptr;     ///< Objects of the rules. The array and its values are owned.
  std::uint32_t ruleCount = 0;  ///< Length of \ref rules.
  std::uint64_t version = 0;    ///< The \ref svg::SVGStyleElement::Rules::version of the rules.
};

/// What the `style` of a rule stores. It lives in the memory of the engine.
struct ScriptRuleStyle {
  JSValue rule = JS_UNDEFINED;  ///< Object of the rule. Owned.
};

/// The JavaScript objects of style sheets and their rules.
class ScriptStyleSheets {
public:
  /// Kinds of objects that differ only in their prototype.
  enum class Prototype : std::uint8_t {
    Sheet,       ///< `CSSStyleSheet`.
    Rule,        ///< `CSSRule`.
    StyleRule,   ///< `CSSStyleRule`.
    ImportRule,  ///< `CSSImportRule`.
    RuleStyle,   ///< `CSSStyleDeclaration` of a rule.
    RuleList,    ///< `CSSRuleList`.
    MediaList,   ///< `MediaList`.
    SheetList,   ///< `StyleSheetList`.
  };

  /// Constructor. \ref start has to be called before all other functions.
  ScriptStyleSheets();

  ScriptStyleSheets(const ScriptStyleSheets&) = delete;
  ScriptStyleSheets& operator=(const ScriptStyleSheets&) = delete;

  /// Register the classes of the objects. Returns whether there was enough memory.
  bool start(JSContext* context);

  /// Set the prototype for a kind of object. Takes ownership of \p value.
  void setPrototype(Prototype kind, JSValue value) {
    prototypes_[static_cast<std::size_t>(kind)] = value;
  }

  /// Get the sheet of an object, or null if \p value is something else.
  ScriptSheet* sheet(JSValueConst value) const {
    return static_cast<ScriptSheet*>(JS_GetOpaque(value, sheetClass_));
  }

  /// Get the rule of an object, or null if \p value is something else.
  ScriptRule* rule(JSValueConst value) const {
    return static_cast<ScriptRule*>(JS_GetOpaque(value, ruleClass_));
  }

  /// Get the object of the rule that a `CSSStyleDeclaration` belongs to, or `undefined` if
  /// \p value is something else. Valid as long as \p value.
  JSValueConst ruleOfStyle(JSValueConst value) const;

  /// Create a sheet without rules. The caller owns the result, which can be an exception.
  JSValue createSheet(JSContext* context) const;

  /// Create a rule that belongs to no sheet. The caller owns the result, which can be an exception.
  JSValue createRule(JSContext* context, const StyleSheetRule& rule) const;

  /**
   * Get the value of `style` of a rule. It is the same object for each call.
   *
   * @param context Context of the engine.
   * @param ruleObject Object of the rule.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue style(JSContext* context, JSValueConst ruleObject) const;

  /**
   * Get memory for the rules of a sheet, so that \ref setRules can store that many.
   *
   * @param context Context of the engine.
   * @param sheet Sheet to change.
   * @param count Number of rules.
   * @return False after throwing because there was not enough memory.
   */
  static bool ReserveRules(JSContext* context, ScriptSheet& sheet, std::size_t count);

  /**
   * Replace the rules of a sheet. The ones that it did not have before now belong to it, and the
   * ones that it does not have any more belong to no sheet.
   *
   * @param context Context of the engine.
   * @param sheetObject Object of the sheet.
   * @param rules Objects of the rules, not more than \ref ReserveRules got memory for.
   * @return False after throwing because there was not enough memory for the value of `cssRules`.
   *     The sheet has the new rules also in that case.
   */
  bool setRules(JSContext* context, JSValueConst sheetObject,
                std::span<const JSValueConst> rules) const;

  /**
   * Create a list, which is an array with a function `item`.
   *
   * @param context Context of the engine.
   * @param kind Kind of list.
   * @param values Values. Takes ownership, also if this fails.
   * @return The object, which the caller owns, or an exception.
   */
  JSValue createList(JSContext* context, Prototype kind, std::span<const JSValue> values) const;

private:
  template <typename T>
  JSValue create(JSContext* context, Prototype kind, JSClassID classId) const;

  JSValueConst prototype(Prototype kind) const {
    return prototypes_[static_cast<std::size_t>(kind)];
  }

  JSClassID sheetClass_ = 0;
  JSClassID ruleClass_ = 0;
  JSClassID styleClass_ = 0;
  /// Owned by the engine until it ends, by \ref Prototype.
  std::array<JSValue, 8> prototypes_;
};

}  // namespace donner::script
