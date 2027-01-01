#include "donner/script/StyleSheetRules.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <span>
#include <utility>
#include <variant>

#include "donner/base/RcString.h"
#include "donner/css/Declaration.h"
#include "donner/css/Rule.h"
#include "donner/css/Serialize.h"
#include "donner/css/parser/DeclarationListParser.h"
#include "donner/css/parser/RuleParser.h"
#include "donner/css/parser/SelectorParser.h"
#include "donner/css/parser/ValueParser.h"

namespace donner::script {

namespace {

using css::ComponentValue;
using css::Token;

using Type = StyleSheetRule::Type;

/// An at-rule that can be in a style sheet, the same ones as in `StylesheetParser`.
struct AtRuleType {
  std::string_view name;
  Type type = Type::Other;
};

constexpr std::array kAtRuleTypes = {
    AtRuleType{"import", Type::Import},
    AtRuleType{"media", Type::Media},
    AtRuleType{"font-face", Type::FontFace},
    AtRuleType{"page", Type::Page},
    AtRuleType{"keyframes", Type::Keyframes},
    AtRuleType{"namespace", Type::Namespace},
    AtRuleType{"counter-style", Type::CounterStyle},
    AtRuleType{"supports", Type::Supports},
    AtRuleType{"container"},
    AtRuleType{"font-feature-values"},
    AtRuleType{"font-palette-values"},
    AtRuleType{"layer"},
    AtRuleType{"property"},
    AtRuleType{"scope"},
    AtRuleType{"starting-style"},
    AtRuleType{"view-transition"},
};

/// Get the kind of an at-rule. Returns nothing if the rule is not valid.
std::optional<Type> TypeOfAtRule(const RcString& name, bool hasBlock) {
  const auto it = std::ranges::find_if(kAtRuleTypes, [&name](const AtRuleType& atRule) {
    return name.equalsLowercase(atRule.name);
  });
  if (it == kAtRuleTypes.end()) {
    return std::nullopt;
  }
  const bool isStatement = it->type == Type::Import || it->type == Type::Namespace;
  const bool canBeEither = it->name == "layer";
  return canBeEither || isStatement != hasBlock ? std::make_optional(it->type) : std::nullopt;
}

/// Get where a valid at-rule can be in a sheet.
StyleSheetRule::Order OrderOfAtRule(Type type, const RcString& name, bool hasBlock) {
  using Order = StyleSheetRule::Order;
  if (type == Type::Import) {
    return Order::Import;
  }
  if (type == Type::Namespace) {
    return Order::Namespace;
  }
  return name.equalsLowercase("layer") && !hasBlock ? Order::LayerStatement : Order::Other;
}

/// Get the place of a rule that a limit of the parser dropped, if it can be valid.
std::optional<StyleSheetRule::Order> OrderOfDroppedRule(const css::InvalidRule& rule) {
  if (rule.type != css::InvalidRule::Type::OverLimit) {
    return std::nullopt;
  }
  if (rule.atRuleName.empty()) {
    return StyleSheetRule::Order::Other;
  }
  const std::optional<Type> type = TypeOfAtRule(rule.atRuleName, rule.atRuleHasBlock);
  return type ? std::make_optional(OrderOfAtRule(*type, rule.atRuleName, rule.atRuleHasBlock))
              : std::nullopt;
}

/// Whether a rule inside a style rule is valid.
bool IsValidNestedRule(const css::BlockContentsItem& item) {
  if (const auto* rule = std::get_if<css::AtRule>(&item.value)) {
    const std::optional<Type> type = TypeOfAtRule(rule->name, rule->block.has_value());
    return type && *type != Type::Import && *type != Type::Namespace;
  }
  const auto& rule = std::get<css::QualifiedRule>(item.value);
  return css::parser::SelectorParser::ParseRelativeComponents(rule.prelude).hasResult();
}

bool IsWhitespace(const ComponentValue& value) {
  return value.isToken<Token::Whitespace>();
}

bool IsCurlyBlock(const ComponentValue& value) {
  return value.is<css::SimpleBlock>() &&
         value.get<css::SimpleBlock>().associatedToken == Token::indexOf<Token::CurlyBracket>();
}

std::span<const ComponentValue> SkipWhitespace(std::span<const ComponentValue> values) {
  while (!values.empty() && IsWhitespace(values.front())) {
    values = values.subspan(1);
  }
  return values;
}

/// Serialize values on one line, without spaces around them.
std::string ToLine(std::span<const ComponentValue> values) {
  // INVARIANT: Trim the values and not their text, which can end with the space of an escape.
  values = SkipWhitespace(values);
  while (!values.empty() && IsWhitespace(values.back())) {
    values = values.first(values.size() - 1);
  }
  std::vector<ComponentValue> line(values.begin(), values.end());
  for (ComponentValue& value : line) {
    if (IsWhitespace(value)) {
      value = ComponentValue(Token(Token::Whitespace(" "), 0));
    }
  }
  return css::SerializeComponentValues(line);
}

/// Get the text of a declaration without spaces that it does not need. The parser counts them, and
/// a long rule must not get over a limit when it is written again.
std::string ToText(const css::Declaration& declaration) {
  return css::SerializeIdentifier(declaration.name) + ":" +
         css::SerializeComponentValues(declaration.values) +
         (declaration.important ? "!important" : "");
}

std::string ToText(const css::AtRule& rule) {
  std::string text = "@" + css::SerializeIdentifier(rule.name);
  if (const std::string prelude = ToLine(rule.prelude); !prelude.empty()) {
    text += " " + prelude;
  }
  if (!rule.block) {
    return text + ";";
  }
  const std::array block = {ComponentValue(css::SimpleBlock(*rule.block))};
  return text + " " + css::SerializeComponentValues(block);
}

std::string ToText(const css::QualifiedRule& rule) {
  const std::array block = {ComponentValue(css::SimpleBlock(rule.block))};
  return ToLine(rule.prelude) + " " + css::SerializeComponentValues(block);
}

/// Get the URL of an `@import` rule from the first value after the name.
std::optional<std::string> ImportUrl(const ComponentValue& value) {
  if (const auto* text = value.tryGetToken<Token::String>()) {
    return std::string(text->value);
  }
  if (const auto* url = value.tryGetToken<Token::Url>()) {
    return std::string(url->value);
  }
  if (!value.is<css::Function>() || !value.get<css::Function>().name.equalsLowercase("url")) {
    return std::nullopt;
  }
  const auto arguments = SkipWhitespace(value.get<css::Function>().values);
  const auto* text = arguments.empty() ? nullptr : arguments.front().tryGetToken<Token::String>();
  return text != nullptr ? std::make_optional<std::string>(text->value) : std::nullopt;
}

/// Whether \p value is the layer or the condition of an `@import` rule, which are before its media
/// queries.
bool IsLayerOrSupports(const ComponentValue& value) {
  if (const auto* ident = value.tryGetToken<Token::Ident>()) {
    return ident->value.equalsLowercase("layer");
  }
  if (!value.is<css::Function>()) {
    return false;
  }
  const RcString& name = value.get<css::Function>().name;
  return name.equalsLowercase("layer") || name.equalsLowercase("supports");
}

/// Checks the order of rules while they are added one after the other.
class OrderChecker {
public:
  /// Add a rule. Returns false if it cannot be after the ones before it.
  bool add(StyleSheetRule::Order rule) {
    // SPEC: CSS Cascade 5, section 6.4.4.2: `@layer` statements can come before the `@import`
    // rules, but not between them.
    if (rule == StyleSheetRule::Order::LayerStatement) {
      last_ = last_ == StyleSheetRule::Order::Import ? StyleSheetRule::Order::Namespace : last_;
      return true;
    }
    if (rule < last_ && rule != StyleSheetRule::Order::Other) {
      return false;
    }
    last_ = rule;
    return true;
  }

private:
  StyleSheetRule::Order last_ = StyleSheetRule::Order::LayerStatement;
};

}  // namespace

/// Creates rules from the results of the parser. Returns nothing for a rule that is not valid.
struct StyleSheetRule::Reader {
  std::optional<StyleSheetRule> operator()(const css::InvalidRule& /*rule*/) const {
    return std::nullopt;
  }

  std::optional<StyleSheetRule> operator()(css::QualifiedRule& rule) const {
    if (!css::parser::SelectorParser::ParseComponents(rule.prelude).hasResult()) {
      return std::nullopt;
    }
    StyleSheetRule result(Type::Style);
    result.prelude_ = ToLine(rule.prelude);
    for (const css::BlockContentsItem& item :
         css::parser::DeclarationListParser::ParseBlockContents(rule.block.values)) {
      const auto* declaration = std::get_if<css::Declaration>(&item.value);
      // SPEC: CSS Nesting, section 4.2: only the declarations before the first nested rule belong
      // to `style`. The others stay at their place between the nested rules.
      if (declaration != nullptr && result.nested_.empty()) {
        result.declarations_ += (result.declarations_.empty() ? "" : ";") + ToText(*declaration);
      } else if (declaration != nullptr) {
        result.nested_.push_back(ToText(*declaration) + ";");
      } else if (IsValidNestedRule(item)) {
        const auto* atRule = std::get_if<css::AtRule>(&item.value);
        result.nested_.push_back(
            atRule != nullptr ? ToText(*atRule) : ToText(std::get<css::QualifiedRule>(item.value)));
      }
    }
    return result;
  }

  std::optional<StyleSheetRule> operator()(const css::AtRule& rule) const {
    const std::optional<Type> type = TypeOfAtRule(rule.name, rule.block.has_value());
    if (!type) {
      return std::nullopt;
    }
    StyleSheetRule result(*type);
    result.prelude_ = ToText(rule);
    result.order_ = OrderOfAtRule(*type, rule.name, rule.block.has_value());
    if (result.type_ != Type::Import) {
      return result;
    }
    std::span<const ComponentValue> values = SkipWhitespace(rule.prelude);
    const std::optional<std::string> url =
        values.empty() ? std::nullopt : ImportUrl(values.front());
    if (!url) {
      return std::nullopt;
    }
    result.importUrl_ = *url;
    values = SkipWhitespace(values.subspan(1));
    while (!values.empty() && IsLayerOrSupports(values.front())) {
      values = SkipWhitespace(values.subspan(1));
    }
    result.importMedia_ = ToLine(values);
    return result;
  }
};

std::optional<StyleSheetRule> StyleSheetRule::Parse(std::string_view text) {
  std::optional<css::Rule> rule = css::parser::RuleParser::ParseRule(text);
  return rule ? std::visit(Reader(), rule->value) : std::nullopt;
}

std::vector<StyleSheetRule> StyleSheetRule::ParseAll(std::string_view text) {
  std::vector<StyleSheetRule> result;
  OrderChecker checker;
  for (css::Rule& rule : css::parser::RuleParser::ParseStylesheet(text)) {
    if (const auto* invalid = std::get_if<css::InvalidRule>(&rule.value)) {
      if (const std::optional<Order> order = OrderOfDroppedRule(*invalid)) {
        (void)checker.add(*order);
      }
      continue;
    }
    std::optional<StyleSheetRule> read = std::visit(Reader(), rule.value);
    if (read && read->canBeReadAgain() && checker.add(read->order())) {
      result.push_back(std::move(*read));
    }
  }
  return result;
}

bool StyleSheetRule::setSelector(std::string_view selector) {
  // INVARIANT: The selector must not contain a block of its own, or end inside a string or a
  // comment. Otherwise the text of the sheet does not have the same rules any more.
  const std::vector<ComponentValue> values = css::parser::ValueParser::Parse(selector);
  const std::optional<StyleSheetRule> rule = Parse(std::string(selector) + "\n{}");
  if (!rule || rule->type_ != Type::Style || std::ranges::any_of(values, IsCurlyBlock)) {
    return false;
  }
  prelude_ = rule->prelude_;
  return true;
}

bool StyleSheetRule::canBeReadAgain() const {
  // INVARIANT: The rule must end with its text. An open comment, string or block would otherwise
  // take in the next rule of the sheet.
  std::vector<css::Rule> rules = css::parser::RuleParser::ParseStylesheet(toText() + "#next { }");
  if (rules.size() != 2) {
    return false;
  }
  const auto* next = std::get_if<css::QualifiedRule>(&rules.back().value);
  if (next == nullptr || next->prelude.empty() || !next->prelude.front().isToken<Token::Hash>()) {
    return false;
  }
  const std::optional<StyleSheetRule> read = std::visit(Reader(), rules.front().value);
  return read && read->type_ == type_ && read->order_ == order_;
}

std::string StyleSheetRule::cssText() const {
  if (type_ != Type::Style) {
    return prelude_;
  }
  // SPEC: CSSOM, section 6.4.2, "serialize a CSS rule": a rule without declarations is `a { }`.
  std::string text = prelude_ + " { ";
  if (const std::string declarations = this->declarations().toText(); !declarations.empty()) {
    text += declarations + " ";
  }
  for (const std::string& item : nested_) {
    text += item + " ";
  }
  return text + "}";
}

std::string StyleSheetRule::toText() const {
  if (type_ != Type::Style) {
    return prelude_;
  }
  std::string text = prelude_ + "{" + declarations_;
  if (!declarations_.empty() && !nested_.empty()) {
    text += ';';
  }
  for (const std::string& item : nested_) {
    text += item;
  }
  return text + "}";
}

void StyleSheetRule::setDeclarations(const InlineStyle& declarations) {
  declarations_ = declarations.toText();
  if (declarations_.ends_with(';')) {
    declarations_.pop_back();
  }
}

bool IsValidOrder(std::span<const StyleSheetRule::Order> rules) {
  OrderChecker checker;
  return std::ranges::all_of(rules,
                             [&checker](StyleSheetRule::Order rule) { return checker.add(rule); });
}

std::vector<std::string> SplitMediaQueries(std::string_view text) {
  std::vector<std::string> result;
  const std::vector<ComponentValue> values = css::parser::ValueParser::Parse(text);
  for (auto begin = values.begin(); begin != values.end();) {
    const auto end = std::find_if(begin, values.end(), [](const ComponentValue& value) {
      return value.isToken<Token::Comma>();
    });
    result.push_back(ToLine({begin, end}));
    begin = end != values.end() ? std::next(end) : end;
  }
  return result;
}

}  // namespace donner::script
