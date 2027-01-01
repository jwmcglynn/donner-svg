#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/script/InlineStyle.h"

namespace donner::script {

/**
 * One rule of a style sheet, as scripts see it.
 *
 * Also keeps rules and declarations that Donner does not use, because browsers show those to
 * scripts. Comments are lost.
 */
class StyleSheetRule {
public:
  /// Kinds of rules. The values are those of `CSSRule.type`.
  enum class Type : std::uint8_t {
    Other = 0,
    Style = 1,
    Import = 3,
    Media = 4,
    FontFace = 5,
    Page = 6,
    Keyframes = 7,
    Namespace = 10,
    CounterStyle = 11,
    Supports = 12,
  };

  /// Kinds of rules that have to be in a certain order.
  enum class Order : std::uint8_t {
    LayerStatement,  ///< For example `@layer a, b;`, which can also be before an `@import` rule.
    Import,
    Namespace,
    Other,
  };

  /// Read a single rule. Returns nothing if \p text is not exactly one valid rule.
  static std::optional<StyleSheetRule> Parse(std::string_view text);

  /// Read the rules of a style sheet, without those that are not valid, are
  /// at a wrong place or cannot be read again.
  static std::vector<StyleSheetRule> ParseAll(std::string_view text);

  /// Kind of the rule.
  Type type() const { return type_; }

  /// Where the rule can be in a sheet.
  Order order() const { return order_; }

  /// Selector of a style rule.
  const std::string& selector() const { return prelude_; }

  /// Set the selector of a style rule. Returns false if it is not valid.
  bool setSelector(std::string_view selector);

  /// Get the declarations of a style rule that are before the first rule inside it.
  InlineStyle declarations() const {
    return InlineStyle(declarations_, InlineStyle::Origin::StyleSheet);
  }

  /// Replace the declarations of a style rule. The rules inside it stay.
  void setDeclarations(const InlineStyle& declarations);

  /// The URL in an `@import` rule.
  const std::string& importUrl() const { return importUrl_; }

  /// The media queries of an `@import` rule.
  const std::string& importMedia() const { return importMedia_; }

  /// Get the text for `cssText`, which has only declarations that apply.
  std::string cssText() const;

  /// Get the text for the style sheet, which has everything and as few spaces as possible.
  std::string toText() const;

  /// Whether \ref toText is this rule and nothing else, also if other rules follow it. It is not if
  /// the rule is about as long as the parser allows, because the text can be a little longer than
  /// the original.
  bool canBeReadAgain() const;

private:
  explicit StyleSheetRule(Type type) : type_(type) {}

  struct Reader;

  Type type_;
  Order order_ = Order::Other;
  std::string prelude_;       ///< Selector, or the whole text of an at-rule.
  std::string declarations_;  ///< Declarations of a style rule before the first rule inside it.
  /// The rest of a style rule: rules, and declarations after them.
  std::vector<std::string> nested_;
  std::string importUrl_;
  std::string importMedia_;
};

/// Whether rules can be in this order. The rules of the kind \ref StyleSheetRule::Order::Other come
/// last.
bool IsValidOrder(std::span<const StyleSheetRule::Order> rules);

/// Split a list of media queries at its commas.
std::vector<std::string> SplitMediaQueries(std::string_view text);

}  // namespace donner::script
