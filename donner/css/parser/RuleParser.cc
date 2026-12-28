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
  explicit RuleParserImpl(std::string_view str, std::size_t startOffset = 0,
                          RuleParser::SecurityStats* securityStats = nullptr)
      : tokenizer_(str, startOffset), securityStats_(securityStats) {}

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

  /// Return the offset just past a leading @charset token, or 0 if there is none, following the
  /// guidelines at https://www.w3.org/TR/css-syntax-3/#determine-the-fallback-encoding
  static std::size_t charsetEnd(std::string_view str) {
    using namespace std::literals;

    constexpr std::string_view kCharsetStart = "@charset \""sv;
    if (!str.starts_with(kCharsetStart)) {
      return 0;
    }

    const size_t charsetRegion = std::min(str.size(), size_t(1024));
    for (size_t i = kCharsetStart.size(); i < charsetRegion; ++i) {
      if (str.substr(i).starts_with("\";")) {
        return i + 2;
      } else if (str[i] == 0x22 || static_cast<uint8_t>(str[i]) > 0x7F) {
        break;
      }
    }

    return 0;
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
        budget.dropRule(token.offset(), 0);
        break;
      }
      result.emplace_back(consumeRule(tokenizer, std::move(token), budget));
    }

    if (securityStats != nullptr) {
      securityStats->rules = result.size();
      securityStats->componentValues = budget.componentValues();
      securityStats->droppedComponentValues = budget.droppedComponentValues();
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
      return consumeQualifiedRule(tokenizer, std::move(firstToken), budget);
    }

    const FileOffset ruleStart = firstToken.offset();
    auto parsingContext = details::ComponentValueParsingContext::ForRule(budget, ruleStart);
    AtRule atRule = consumeAtRule(tokenizer, std::move(firstToken.get<Token::AtKeyword>()),
                                  ParseMode::Keep, parsingContext);
    atRule.sourceOffset = ruleStart;
    if (atRule.name.equalsLowercase("charset")) {
      return Rule(InvalidRule());
    }
    if (parsingContext.resourceLimitExceeded()) {
      InvalidRule dropped(InvalidRule::Type::OverLimit);
      dropped.atRuleName = atRule.name;
      dropped.atRuleHasBlock = atRule.block.has_value();
      return Rule(std::move(dropped));
    }
    return Rule(std::move(atRule));
  }

  /// Consume a qualified rule, per https://www.w3.org/TR/css-syntax-3/#consume-qualified-rule
  static Rule consumeQualifiedRule(details::Tokenizer& tokenizer, Token&& firstToken,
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
          return Rule(InvalidRule(InvalidRule::Type::OverLimit));
        }
        return Rule(QualifiedRule(std::move(prelude), std::move(block)));
      }

      auto component =
          consumeComponentValue(tokenizer, std::move(token), ParseMode::Keep, parsingContext);
      if (!parsingContext.resourceLimitExceeded()) {
        prelude.emplace_back(std::move(component));
      }
      token = tokenizer.next();
    }
    return Rule(InvalidRule());
  }

  details::Tokenizer tokenizer_;
  RuleParser::SecurityStats* securityStats_ = nullptr;
};

}  // namespace

std::vector<Rule> RuleParser::ParseStylesheet(std::string_view str, SecurityStats* securityStats) {
  RuleParserImpl parser(str, RuleParserImpl::charsetEnd(str), securityStats);
  return parser.parseListOfRules(ListOfRulesFlags::TopLevel);
}

std::vector<Rule> RuleParser::ParseListOfRules(std::string_view str, SecurityStats* securityStats) {
  RuleParserImpl parser(str, RuleParserImpl::charsetEnd(str), securityStats);
  return parser.parseListOfRules(ListOfRulesFlags::None);
}

std::optional<Rule> RuleParser::ParseRule(std::string_view str) {
  RuleParserImpl parser(str);
  return parser.parseRule();
}

}  // namespace donner::css::parser
