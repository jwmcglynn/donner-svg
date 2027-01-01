#pragma once
/// @file

#include <optional>
#include <vector>

#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "donner/script/StyleSheetRules.h"
#include "donner/svg/SVGElement.h"
#include "quickjs.h"

namespace donner::script {

/// Read a rule. Throws and returns nothing if \p ruleObject is not a rule.
std::optional<StyleSheetRule> ReadRule(DomCall& call, JSValueConst ruleObject);

/**
 * Change a rule, and the style sheet that it belongs to.
 *
 * @param call The call.
 * @param ruleObject Object of the rule.
 * @param rule New contents of the rule.
 * @return `undefined`, or an exception. The rule stays the same then.
 */
JSValue WriteRule(DomCall& call, JSValueConst ruleObject, const StyleSheetRule& rule);

/**
 * Get the style sheets of elements.
 *
 * @param call The call.
 * @param elements Elements of the type `<style>`.
 * @return Value of `document.styleSheets`, or an exception.
 */
JSValue StyleSheetsOf(DomCall& call, const std::vector<svg::SVGElement>& elements);

/**
 * Add the classes `CSSStyleSheet` and `CSSRule`, and those that belong to them. \ref
 * AddElementClasses adds the property `sheet`.
 *
 * @param builder Creates the classes.
 */
void AddStyleSheetFunctions(ClassBuilder& builder);

/// Getter of `sheet` of a `<style>` element.
JSValue GetSheet(DomCall& call);

}  // namespace donner::script
