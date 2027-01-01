#pragma once
/// @file

#include <optional>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/css/Stylesheet.h"

/**
 * Donner CSS library, a standalone composable CSS parser.
 *
 * This library is designed to be used in other projects, and provides building blocks to add CSS
 * parsing to any application. This is used by Donner itself to parse SVG stylesheets, but it can be
 * used for HTML-based CSS as well.
 *
 * This library includes support for parsing rules and declarations, as well as matching selectors
 * against a DOM tree.
 *
 * To get started, parse a Stylesheet using \ref CSS::ParseStylesheet, and then use the returned
 * \ref Stylesheet object to match against a DOM tree:
 * ```
 * ParseWarningSink warnings;
 * auto stylesheet = CSS::ParseStylesheet("svg { fill: red; }", warnings);
 * for (const css::SelectorRule& rule : stylesheet.rules()) {
 *   if (css::SelectorMatchResult match = rule.selector.matches(domNode)) {
 *     applyDeclaration(rule.declarations, match.specificity);
 *   }
 * }
 * ```
 */
namespace donner::css {

/**
 * Public API for parsing CSS.
 */
class CSS {
public:
  /**
   * Parse a CSS stylesheet into a list of selectors and their associated declarations, which is
   * wrapped into a \ref Stylesheet object.
   *
   * No declaration is supported in `@supports` conditions, and `@font-face` rules keep every `src`
   * entry with a valid grammar, whatever its `format()` and `tech()`. To decide these, use
   * \ref parser::StylesheetParser with \ref parser::StylesheetParserOptions.
   *
   * @param str Input stylesheet string.
   * @param warningSink Sink to collect warnings (e.g. invalid selectors).
   * @return Parsed stylesheet.
   */
  static Stylesheet ParseStylesheet(std::string_view str, ParseWarningSink& warningSink);

  /**
   * Parse a `style=""` attribute into a list of \ref Declaration.
   *
   * For example:
   * ```
   * style="fill:red; stroke:blue"
   * ```
   *
   * Returns two declarations, one for `fill` and one for `stroke`.
   *
   * @param str Input style attribute string.
   * @return Parsed declarations.
   */
  static std::vector<Declaration> ParseStyleAttribute(std::string_view str);

  /**
   * Parse a CSS selector string into a \ref Selector object, which can be used to implement
   * querySelector and similar APIs.
   *
   * @param str Input selector string, e.g. "svg > rect".
   * @return Parsed selector, or std::nullopt if the selector is invalid.
   */
  static std::optional<Selector> ParseSelector(std::string_view str);

  /**
   * Parse the value of a declaration, without checking which property it is for.
   *
   * @param str Value, e.g. "rgb(1, 2, 3)".
   * @return Parsed value, or std::nullopt if it is nested too deeply or too long for a stylesheet.
   */
  static std::optional<std::vector<ComponentValue>> ParseValue(std::string_view str);

  /**
   * Evaluate the condition of an `@supports` rule.
   *
   * @param condition Condition, e.g. "(fill: red) and (not selector(:unknown))". A selector with a
   *   namespace prefix is not supported.
   * @param supportsDeclaration Decides whether one declaration is supported.
   * @return Whether the condition is true, or std::nullopt if it is not valid, or if it is nested
   *   too deeply or too long for a stylesheet.
   */
  static std::optional<bool> EvaluateSupportsCondition(
      std::string_view condition, bool (*supportsDeclaration)(const Declaration& declaration));
};

}  // namespace donner::css
