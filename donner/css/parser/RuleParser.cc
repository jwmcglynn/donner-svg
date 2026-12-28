#include "donner/css/parser/RuleParser.h"

#include "donner/css/parser/details/ComponentValueParser.h"
#include "donner/css/parser/details/Tokenizer.h"

namespace donner::css::parser {

namespace {

enum class ListOfRulesFlags { None, TopLevel };

using details::consumeAtRule;
using details::ParseMode;

class RuleParserImpl {
public:
  RuleParserImpl(std::string_view str, RuleParser::SecurityStats* securityStats = nullptr)
      : tokenizer_(str), securityStats_(securityStats) {}

  std::vector<Rule> parseListOfRules(ListOfRulesFlags flags) {
    return consumeListOfRules(tokenizer_, flags, securityStats_);
  }

  std::optional<Rule> parseRule() {
    Token token = nextAfterWhitespace();
    if (details::isEndOfInput(token)) {
      return std::nullopt;
    }

    details::ComponentValueParsingBudget budget;
    Rule result = consumeRule(tokenizer_, std::move(token), budget);
    if (std::holds_alternative<InvalidRule>(result.value)) {
      return result;
    }
    if (!details::isEndOfInput(nextAfterWhitespace())) {
      return Rule(InvalidRule(InvalidRule::Type::ExtraInput));
    }
    return result;
  }

  /// Remove a @charset token following the guidelines at
  /// https://www.w3.org/TR/css-syntax-3/#determine-the-fallback-encoding
  static std::string_view maybeRemoveCharset(std::string_view str) {
    using namespace std::literals;

    constexpr std::string_view kCharsetStart = "@charset \""sv;
    if (!str.starts_with(kCharsetStart)) {
      return str;
    }

    const size_t charsetRegion = std::min(str.size(), size_t(1024));
    for (size_t i = kCharsetStart.size(); i < charsetRegion; ++i) {
      if (str.substr(i).starts_with("\";")) {
        return str.substr(i + 2);
      } else if (str[i] == 0x22 || static_cast<uint8_t>(str[i]) > 0x7F) {
        break;
      }
    }

    return str;
  }

  /// Consume a list of rules, per https://www.w3.org/TR/css-syntax-3/#consume-list-of-rules
  static std::vector<Rule> consumeListOfRules(details::Tokenizer& tokenizer, ListOfRulesFlags flags,
                                              RuleParser::SecurityStats* securityStats = nullptr) {
    std::vector<Rule> result;
    details::ComponentValueParsingBudget budget;

    while (!tokenizer.isEOF() && !budget.resourceLimitExceeded()) {
      Token token = tokenizer.next();
      if (isBetweenRules(token, flags)) {
        continue;
      }
      if (result.size() >= RuleParser::kMaximumRules) {
        budget.dropRule(token.offset());
        break;
      }
      result.emplace_back(consumeRule(tokenizer, std::move(token), budget));
    }

    if (securityStats != nullptr) {
      securityStats->rules = result.size();
      securityStats->componentValues = budget.componentValues();
      securityStats->rejected = budget.firstDroppedRule().has_value();
      securityStats->firstDroppedRule = budget.firstDroppedRule();
    }
    return result;
  }

private:
  Token nextAfterWhitespace() {
    Token token = tokenizer_.next();
    while (token.is<Token::Whitespace>()) {
      token = tokenizer_.next();
    }
    return token;
  }

  static bool isBetweenRules(const Token& token, ListOfRulesFlags flags) {
    return token.is<Token::Whitespace>() || details::isEndOfInput(token) ||
           (flags == ListOfRulesFlags::TopLevel &&
            (token.is<Token::CDO>() || token.is<Token::CDC>()));
  }

  /// Consume the at-rule or qualified rule that starts with \p firstToken. Returns an \ref
  /// InvalidRule if there is no valid rule, or if the rule is over a limit.
  static Rule consumeRule(details::Tokenizer& tokenizer, Token&& firstToken,
                          details::ComponentValueParsingBudget& budget) {
    if (!firstToken.is<Token::AtKeyword>()) {
      auto maybeQualifiedRule = consumeQualifiedRule(tokenizer, std::move(firstToken), budget);
      return maybeQualifiedRule ? Rule(std::move(*maybeQualifiedRule)) : Rule(InvalidRule());
    }

    const FileOffset ruleStart = firstToken.offset();
    auto parsingContext = details::ComponentValueParsingContext::ForRule(budget, ruleStart);
    AtRule atRule = consumeAtRule(tokenizer, std::move(firstToken.get<Token::AtKeyword>()),
                                  ParseMode::Keep, parsingContext);
    atRule.sourceOffset = ruleStart;
    if (parsingContext.resourceLimitExceeded() || atRule.name.equalsLowercase("charset")) {
      return Rule(InvalidRule());
    }
    return Rule(std::move(atRule));
  }

  /// Consume a qualified rule, per https://www.w3.org/TR/css-syntax-3/#consume-qualified-rule
  static std::optional<QualifiedRule> consumeQualifiedRule(
      details::Tokenizer& tokenizer, Token&& firstToken,
      details::ComponentValueParsingBudget& budget) {
    std::vector<ComponentValue> prelude;
    auto parsingContext =
        details::ComponentValueParsingContext::ForRule(budget, firstToken.offset());
    Token token = std::move(firstToken);

    while (!details::isEndOfInput(token) && !parsingContext.listBudgetExhausted()) {
      if (token.is<Token::CurlyBracket>()) {
        SimpleBlock block =
            consumeSimpleBlock(tokenizer, std::move(token), ParseMode::Keep, parsingContext);
        if (parsingContext.resourceLimitExceeded()) {
          return std::nullopt;
        }
        return QualifiedRule(std::move(prelude), std::move(block));
      }

      auto component =
          consumeComponentValue(tokenizer, std::move(token), ParseMode::Keep, parsingContext);
      if (!parsingContext.resourceLimitExceeded()) {
        prelude.emplace_back(std::move(component));
      }
      token = tokenizer.next();
    }
    return std::nullopt;
  }

  details::Tokenizer tokenizer_;
  RuleParser::SecurityStats* securityStats_ = nullptr;
};

std::vector<Rule> RebaseAtRuleSourceOffsets(std::vector<Rule> rules, std::size_t prefixBytes) {
  for (Rule& rule : rules) {
    if (auto* atRule = std::get_if<AtRule>(&rule.value)) {
      atRule->sourceOffset = atRule->sourceOffset.addParentOffset(FileOffset::Offset(prefixBytes));
    }
  }
  return rules;
}

std::vector<Rule> ParseRulesAfterCharset(std::string_view str, ListOfRulesFlags flags,
                                         RuleParser::SecurityStats* securityStats) {
  const std::string_view body = RuleParserImpl::maybeRemoveCharset(str);
  const std::size_t prefixBytes = str.size() - body.size();
  RuleParserImpl parser(body, securityStats);
  auto rules = RebaseAtRuleSourceOffsets(parser.parseListOfRules(flags), prefixBytes);
  if (securityStats != nullptr && securityStats->firstDroppedRule) {
    securityStats->firstDroppedRule =
        securityStats->firstDroppedRule->addParentOffset(FileOffset::Offset(prefixBytes));
  }
  return rules;
}

}  // namespace

std::vector<Rule> RuleParser::ParseStylesheet(std::string_view str, SecurityStats* securityStats) {
  return ParseRulesAfterCharset(str, ListOfRulesFlags::TopLevel, securityStats);
}

std::vector<Rule> RuleParser::ParseListOfRules(std::string_view str, SecurityStats* securityStats) {
  return ParseRulesAfterCharset(str, ListOfRulesFlags::None, securityStats);
}

std::optional<Rule> RuleParser::ParseRule(std::string_view str) {
  RuleParserImpl parser(str);
  return parser.parseRule();
}

}  // namespace donner::css::parser
