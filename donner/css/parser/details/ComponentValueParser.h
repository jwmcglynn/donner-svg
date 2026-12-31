#pragma once

#include <concepts>
#include <cstddef>
#include <functional>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/css/Declaration.h"
#include "donner/css/Token.h"
#include "donner/css/parser/details/Common.h"
#include "donner/css/parser/details/Tokenizer.h"

namespace donner::css::parser::details {

enum class WhitespaceHandling { Keep, TrimLeadingAndTrailing };

struct ComponentValueParsingBudget {
  static constexpr std::size_t kMaximumComponentValues = 64 * 1024;

  [[nodiscard]] bool reserveValue() {
    if (resourceLimitExceeded_ || componentValues_ >= kMaximumComponentValues) {
      resourceLimitExceeded_ = true;
      return false;
    }
    ++componentValues_;
    return true;
  }

  [[nodiscard]] std::size_t componentValues() const { return componentValues_; }
  [[nodiscard]] bool resourceLimitExceeded() const { return resourceLimitExceeded_; }
  void reject() { resourceLimitExceeded_ = true; }

  /// Record that a limit drops the rule that starts at \p ruleStart, of which \p componentValues
  /// are charged so far.
  void dropRule(const FileOffset& ruleStart, std::size_t componentValues) {
    droppedComponentValues_ += componentValues;
    if (!firstDroppedRule_) {
      firstDroppedRule_ = ruleStart;
    }
  }

  /// Record that one more charged value belongs to a dropped rule.
  void dropValue() { ++droppedComponentValues_; }

  /// Part of \ref componentValues that belongs to dropped rules, so nothing of it is kept.
  [[nodiscard]] std::size_t droppedComponentValues() const { return droppedComponentValues_; }

  /// Start of the first rule that a limit dropped, if any.
  [[nodiscard]] const std::optional<FileOffset>& firstDroppedRule() const {
    return firstDroppedRule_;
  }

private:
  std::size_t componentValues_ = 0;
  std::size_t droppedComponentValues_ = 0;
  bool resourceLimitExceeded_ = false;
  std::optional<FileOffset> firstDroppedRule_;
};

/**
 * Bounds the component values and the nesting depth of one construct, such as a declaration value
 * or a rule.
 *
 * By default, a construct over its value limit also rejects the aggregate budget, so that the
 * caller stops. A context from \ref ForRule drops only its own rule: the parser reads on to the
 * real end of the rule, keeps nothing of it, and still charges what it reads to the aggregate
 * budget.
 */
struct ComponentValueParsingContext {
  explicit ComponentValueParsingContext(ComponentValueParsingBudget* aggregateBudget = nullptr)
      : aggregateBudget_(aggregateBudget) {}

  /**
   * Create the context of one rule in a list of rules.
   *
   * @param listBudget Budget of the whole list, which must outlive the context.
   * @param ruleStart Offset of the first token of the rule.
   */
  static ComponentValueParsingContext ForRule(ComponentValueParsingBudget& listBudget,
                                              const FileOffset& ruleStart) {
    ComponentValueParsingContext context(&listBudget);
    context.ruleStart_ = ruleStart;
    return context;
  }

  /// Create the context of a rule at \p ruleStart, directly inside the block of this rule.
  [[nodiscard]] ComponentValueParsingContext forNestedRule(const FileOffset& ruleStart) const {
    ComponentValueParsingContext context = ForRule(*aggregateBudget_, ruleStart);
    context.depth_ = depth_ + 1;
    return context;
  }

  static constexpr std::size_t kMaximumComponentValues = 16 * 1024;

  /// The parser caps block/function nesting at this depth.
  static constexpr int kMaximumNestingDepth = 64;

  [[nodiscard]] bool hitLimitAtExtraDepth(int extraDepth) const {
    return depth_ + extraDepth > kMaximumNestingDepth;
  }

  /// Whether this context is from \ref ForRule, so going over a limit drops only its rule.
  [[nodiscard]] bool isRule() const { return ruleStart_.has_value(); }

  /// Whether each rule in the block of this rule can have a context of its own.
  [[nodiscard]] bool canNestRules() const {
    return isRule() && !resourceLimitExceeded_ && depth_ < kMaximumNestingDepth;
  }

  /// Whether the budget of the list of rules is used up, so there is no use in reading on.
  [[nodiscard]] bool listBudgetExhausted() const {
    return isRule() && aggregateBudget_->resourceLimitExceeded();
  }

  /// Record that this construct is over a limit.
  void exceedLimit() {
    if (resourceLimitExceeded_) {
      return;
    }
    resourceLimitExceeded_ = true;
    if (isRule()) {
      aggregateBudget_->dropRule(*ruleStart_, componentValues_);
    } else if (aggregateBudget_ != nullptr) {
      aggregateBudget_->reject();
    }
  }

  /**
   * Charge one component value.
   *
   * @return True if the parser can read the value. For a rule that is over its own limit, this
   *   stays true until the aggregate budget is used up, so that the parser finds the end of the
   *   rule.
   */
  [[nodiscard]] bool reserveValue() {
    if (resourceLimitExceeded_ || componentValues_ >= kMaximumComponentValues) {
      exceedLimit();
      if (!isRule()) {
        return false;
      }
    }
    if (aggregateBudget_ != nullptr && !aggregateBudget_->reserveValue()) {
      exceedLimit();
      return false;
    }
    ++componentValues_;
    if (resourceLimitExceeded_) {
      aggregateBudget_->dropValue();
    }
    return true;
  }

  /// Whether this construct is over a limit, so the caller must not keep any of it.
  [[nodiscard]] bool resourceLimitExceeded() const { return resourceLimitExceeded_; }

private:
  int depth_ = 0;
  std::size_t componentValues_ = 0;
  bool resourceLimitExceeded_ = false;
  ComponentValueParsingBudget* aggregateBudget_ = nullptr;
  std::optional<FileOffset> ruleStart_;  ///< Set only for a context from \ref ForRule.
};

[[maybe_unused]] static inline TokenIndex simpleBlockEnding(TokenIndex startTokenIndex) {
  if (startTokenIndex == Token::indexOf<Token::CurlyBracket>()) {
    return Token::indexOf<Token::CloseCurlyBracket>();
  } else if (startTokenIndex == Token::indexOf<Token::SquareBracket>()) {
    return Token::indexOf<Token::CloseSquareBracket>();
  } else if (startTokenIndex == Token::indexOf<Token::Parenthesis>()) {
    return Token::indexOf<Token::CloseParenthesis>();
  } else {
    UTILS_UNREACHABLE();
  }
}

/// Whether \p token ends the input. A comment that is never closed runs to the end of the input,
/// see https://www.w3.org/TR/css-syntax-3/#consume-comment, so it does too.
inline bool isEndOfInput(const Token& token) {
  const auto* error = token.tryGet<Token::ErrorToken>();
  return token.is<Token::EofToken>() ||
         (error && error->type == Token::ErrorToken::Type::EofInComment);
}

/// The token that ends the block or function that \p token opens, or \c std::nullopt if it opens
/// neither.
inline std::optional<TokenIndex> matchingCloser(const Token& token) {
  if (token.is<Token::Function>()) {
    return Token::indexOf<Token::CloseParenthesis>();
  }
  if (token.is<Token::CurlyBracket>() || token.is<Token::SquareBracket>() ||
      token.is<Token::Parenthesis>()) {
    return simpleBlockEnding(token.tokenIndex());
  }
  return std::nullopt;
}

template <TokenizerLike<Token> T>
Function consumeFunction(T& tokenizer, Token::Function&& functionToken, const FileOffset& offset,
                         ParseMode mode, ComponentValueParsingContext& parsingContext);
template <TokenizerLike<Token> T>
SimpleBlock consumeSimpleBlock(T& tokenizer, Token&& firstToken, ParseMode mode,
                               ComponentValueParsingContext& parsingContext);

/// Consume a component value, per https://www.w3.org/TR/css-syntax-3/#consume-component-value
template <TokenizerLike<Token> T>
ComponentValue consumeComponentValue(T& tokenizer, Token&& token, ParseMode mode,
                                     ComponentValueParsingContext& parsingContext) {
  if (!parsingContext.reserveValue()) {
    return ComponentValue(std::move(token));
  }
  if (token.is<Token::CurlyBracket>() || token.is<Token::SquareBracket>() ||
      token.is<Token::Parenthesis>()) {
    return ComponentValue(consumeSimpleBlock(tokenizer, std::move(token), mode, parsingContext));
  } else if (token.is<Token::Function>()) {
    return ComponentValue(consumeFunction(tokenizer, std::move(token.get<Token::Function>()),
                                          token.offset(), mode, parsingContext));
  } else {
    return ComponentValue(token);
  }
}

/// Parse a list of component values, per
/// https://www.w3.org/TR/css-syntax-3/#parse-list-of-component-values
template <TokenizerLike<Token> T>
std::vector<ComponentValue> parseListOfComponentValues(
    T& tokenizer, WhitespaceHandling whitespace = WhitespaceHandling::Keep) {
  std::vector<ComponentValue> result;
  ComponentValueParsingContext parsingContext;

  while (!tokenizer.isEOF()) {
    Token token = tokenizer.next();
    if (whitespace == WhitespaceHandling::TrimLeadingAndTrailing && result.empty() &&
        token.is<Token::Whitespace>()) {
      continue;
    }

    if (!isEndOfInput(token)) {
      ComponentValue value =
          consumeComponentValue(tokenizer, std::move(token), ParseMode::Keep, parsingContext);
      if (!parsingContext.resourceLimitExceeded()) {
        result.emplace_back(std::move(value));
      }
    }
  }

  if (whitespace == WhitespaceHandling::TrimLeadingAndTrailing) {
    while (!result.empty() && result.back().isToken<Token::Whitespace>()) {
      result.pop_back();
    }
  }

  return result;
}

/// Read the component value that starts with \p token, and keep nothing. This does not recurse, so
/// it finds the end of a value at any nesting depth.
template <TokenizerLike<Token> T>
void skipComponentValue(T& tokenizer, Token token, ComponentValueParsingContext& parsingContext) {
  // INVARIANT: Charge each entry to the budget, or nested blocks can grow this without a bound.
  std::vector<TokenIndex> closers;

  while (!isEndOfInput(token)) {
    if (!closers.empty() && token.tokenIndex() == closers.back()) {
      closers.pop_back();
    } else if (!parsingContext.reserveValue()) {
      return;
    } else if (const std::optional<TokenIndex> closer = matchingCloser(token)) {
      closers.push_back(*closer);
    }

    if (closers.empty()) {
      return;
    }
    token = tokenizer.next();
  }
}

/// Record the authored extent of \p construct, a \ref Function or \ref SimpleBlock that \p closer
/// ends.
template <typename Construct>
void recordAuthoredExtent(Construct& construct, const Token& closer) {
  if (closer.sourceByteLength() && construct.sourceOffset.offset && closer.offset().offset) {
    construct.sourceByteLength =
        *closer.offset().offset - *construct.sourceOffset.offset + closer.sourceByteLength();
  }
}

using NestedConstruct = std::variant<SimpleBlock, Function>;

struct ComponentValueFrame {
  NestedConstruct construct;
  TokenIndex closer;
};

inline std::vector<ComponentValue>& nestedValues(NestedConstruct& construct) {
  return std::visit([](auto& value) -> std::vector<ComponentValue>& { return value.values; },
                    construct);
}

inline void setNestedClosedAtEof(NestedConstruct& construct) {
  std::visit([](auto& value) { value.closedAtEof = true; }, construct);
}

inline void recordNestedAuthoredExtent(NestedConstruct& construct, const Token& closer) {
  std::visit([&closer](auto& value) { recordAuthoredExtent(value, closer); }, construct);
}

inline ComponentValue nestedToComponentValue(NestedConstruct&& construct) {
  return std::visit([](auto&& value) { return ComponentValue(std::move(value)); },
                    std::move(construct));
}

inline void finishNestedFrame(std::vector<ComponentValueFrame>& childFrames,
                              NestedConstruct& rootConstruct, bool& done, ParseMode mode,
                              const ComponentValueParsingContext& parsingContext) {
  if (childFrames.empty()) {
    done = true;
    return;
  }
  NestedConstruct finished = std::move(childFrames.back().construct);
  childFrames.pop_back();
  if (mode == ParseMode::Keep && !parsingContext.resourceLimitExceeded()) {
    NestedConstruct& parent = childFrames.empty() ? rootConstruct : childFrames.back().construct;
    nestedValues(parent).emplace_back(nestedToComponentValue(std::move(finished)));
  }
}

inline bool tryPushChildFrame(std::vector<ComponentValueFrame>& childFrames, Token&& token) {
  const std::optional<TokenIndex> closer = matchingCloser(token);
  if (!closer.has_value()) {
    return false;
  }
  if (token.is<Token::Function>()) {
    childFrames.push_back(ComponentValueFrame{
        Function(std::move(token.get<Token::Function>().name), token.offset()), *closer});
  } else {
    childFrames.push_back(
        ComponentValueFrame{SimpleBlock(token.tokenIndex(), token.offset()), *closer});
  }
  return true;
}

template <TokenizerLike<Token> T>
void consumeNestedChildToken(T& tokenizer, Token&& token,
                             std::vector<ComponentValueFrame>& childFrames,
                             NestedConstruct& rootConstruct, bool& done, ParseMode mode,
                             ComponentValueParsingContext& parsingContext) {
  const int extraDepth = static_cast<int>(childFrames.size()) + 1;
  if (parsingContext.hitLimitAtExtraDepth(extraDepth)) {
    if (!parsingContext.isRule()) {
      finishNestedFrame(childFrames, rootConstruct, done, mode, parsingContext);
      return;
    }
    parsingContext.exceedLimit();
    skipComponentValue(tokenizer, std::move(token), parsingContext);
    return;
  }

  if (!parsingContext.reserveValue()) {
    return;
  }
  if (!tryPushChildFrame(childFrames, std::move(token)) && mode == ParseMode::Keep &&
      !parsingContext.resourceLimitExceeded()) {
    NestedConstruct& active = childFrames.empty() ? rootConstruct : childFrames.back().construct;
    nestedValues(active).emplace_back(std::move(token));
  }
}

/// Consume a \ref SimpleBlock or \ref Function iteratively using a heap-backed stack for nested
/// children (zero frame-vector allocation for flat constructs) and O(1) call-stack frames.
template <TokenizerLike<Token> T>
NestedConstruct consumeNestedComponentValue(T& tokenizer, NestedConstruct rootConstruct,
                                            TokenIndex rootCloser, ParseMode mode,
                                            ComponentValueParsingContext& parsingContext) {
  std::vector<ComponentValueFrame> childFrames;
  bool done = false;
  bool sawEndOfInput = false;

  while (!done) {
    NestedConstruct& active = childFrames.empty() ? rootConstruct : childFrames.back().construct;
    const TokenIndex activeCloser = childFrames.empty() ? rootCloser : childFrames.back().closer;

    if (sawEndOfInput || tokenizer.isEOF()) {
      setNestedClosedAtEof(active);
      finishNestedFrame(childFrames, rootConstruct, done, mode, parsingContext);
      continue;
    }
    if (parsingContext.listBudgetExhausted()) {
      return rootConstruct;
    }

    Token token = tokenizer.next();
    if (isEndOfInput(token)) {
      sawEndOfInput = true;
      setNestedClosedAtEof(active);
      finishNestedFrame(childFrames, rootConstruct, done, mode, parsingContext);
      continue;
    }
    if (token.tokenIndex() == activeCloser) {
      recordNestedAuthoredExtent(active, token);
      finishNestedFrame(childFrames, rootConstruct, done, mode, parsingContext);
      continue;
    }

    consumeNestedChildToken(tokenizer, std::move(token), childFrames, rootConstruct, done, mode,
                            parsingContext);
  }

  return rootConstruct;
}

/// Consume a simple block, per https://www.w3.org/TR/css-syntax-3/#consume-simple-block
template <TokenizerLike<Token> T>
SimpleBlock consumeSimpleBlock(T& tokenizer, Token&& firstToken, ParseMode mode,
                               ComponentValueParsingContext& parsingContext) {
  SimpleBlock initial(firstToken.tokenIndex(), firstToken.offset());
  const TokenIndex closer = simpleBlockEnding(firstToken.tokenIndex());
  return std::get<SimpleBlock>(
      consumeNestedComponentValue(tokenizer, std::move(initial), closer, mode, parsingContext));
}

/// Consume a function, per https://www.w3.org/TR/css-syntax-3/#consume-function
template <TokenizerLike<Token> T>
Function consumeFunction(T& tokenizer, Token::Function&& functionToken, const FileOffset& offset,
                         ParseMode mode, ComponentValueParsingContext& parsingContext) {
  Function initial(std::move(functionToken.name), offset);
  return std::get<Function>(consumeNestedComponentValue(tokenizer, std::move(initial),
                                                        Token::indexOf<Token::CloseParenthesis>(),
                                                        mode, parsingContext));
}

/// Whether the block of the at-rule \p name holds rules, each with a limit of its own.
inline bool isGroupingRule(const RcString& name) {
  return name.equalsLowercase("media") || name.equalsLowercase("supports") ||
         name.equalsLowercase("layer");
}

template <TokenizerLike<Token> T>
SimpleBlock consumeAtRuleBlock(T& tokenizer, Token&& firstToken, bool grouping, ParseMode mode,
                               ComponentValueParsingContext& parsingContext);

/**
 * Collects the component values of the rules in the block of a grouping rule, such as `@media`.
 * Each rule has a context of its own, so a rule over a limit is dropped alone.
 */
template <TokenizerLike<Token> T>
class GroupedRulesReader {
public:
  /**
   * @param tokenizer Tokenizer that the rules come from.
   * @param groupContext Context of the grouping rule.
   * @param values Destination for the values of the rules that are kept.
   */
  GroupedRulesReader(T& tokenizer, const ComponentValueParsingContext& groupContext,
                     std::vector<ComponentValue>& values)
      : tokenizer_(tokenizer),
        groupContext_(groupContext),
        values_(values),
        context_(groupContext) {}

  /// Read the component value that starts with \p token.
  void readValue(Token&& token) {
    if (kind_ == Kind::BetweenRules) {
      startRule(token);
    }
    const bool endsRule = kind_ == Kind::BetweenRules || token.is<Token::CurlyBracket>() ||
                          (kind_ != Kind::StyleRule && token.is<Token::Semicolon>());

    ComponentValue value = consumeValue(std::move(token));
    if (!context_.resourceLimitExceeded()) {
      values_.emplace_back(std::move(value));
    }
    if (endsRule) {
      finishRule();
    }
  }

  /// End the current rule, if any. Removes what was read of it if it is over a limit.
  void finishRule() {
    if (context_.resourceLimitExceeded()) {
      values_.erase(values_.begin() + static_cast<std::ptrdiff_t>(ruleBegin_), values_.end());
    }
    ruleBegin_ = values_.size();
    kind_ = Kind::BetweenRules;
  }

private:
  enum class Kind { BetweenRules, StyleRule, AtRule, GroupingRule };

  void startRule(const Token& token) {
    context_ = groupContext_.forNestedRule(token.offset());
    if (const auto* keyword = token.tryGet<Token::AtKeyword>()) {
      kind_ = isGroupingRule(keyword->value) ? Kind::GroupingRule : Kind::AtRule;
    } else if (!token.is<Token::Whitespace>()) {
      kind_ = Kind::StyleRule;
    }
  }

  ComponentValue consumeValue(Token&& token) {
    if (kind_ == Kind::GroupingRule && token.is<Token::CurlyBracket>() && context_.reserveValue()) {
      return ComponentValue(consumeAtRuleBlock(tokenizer_, std::move(token), /*grouping=*/true,
                                               ParseMode::Keep, context_));
    }
    return consumeComponentValue(tokenizer_, std::move(token), ParseMode::Keep, context_);
  }

  T& tokenizer_;
  const ComponentValueParsingContext& groupContext_;
  std::vector<ComponentValue>& values_;
  ComponentValueParsingContext context_;  ///< Context of the current rule.
  std::size_t ruleBegin_ = 0;             ///< Index in \ref values_ of the current rule.
  Kind kind_ = Kind::BetweenRules;
};

/// Consume the block of a grouping rule. The result is the same as from \ref consumeSimpleBlock,
/// without the rules that are over a limit.
template <TokenizerLike<Token> T>
SimpleBlock consumeGroupingBlock(T& tokenizer, const Token& firstToken,
                                 const ComponentValueParsingContext& groupContext) {
  SimpleBlock result(firstToken.tokenIndex(), firstToken.offset());
  GroupedRulesReader<T> rules(tokenizer, groupContext, result.values);

  while (!tokenizer.isEOF() && !groupContext.listBudgetExhausted()) {
    Token token = tokenizer.next();
    if (isEndOfInput(token)) {
      break;
    }
    if (token.is<Token::CloseCurlyBracket>()) {
      rules.finishRule();
      recordAuthoredExtent(result, token);
      return result;
    }
    rules.readValue(std::move(token));
  }

  rules.finishRule();
  result.closedAtEof = !groupContext.listBudgetExhausted();
  return result;
}

/**
 * Consume the block of an at-rule.
 *
 * @param tokenizer Tokenizer, just past \p firstToken.
 * @param firstToken The `{` that opens the block.
 * @param grouping Whether the block holds rules, see \ref isGroupingRule.
 * @param mode Whether to keep the values.
 * @param parsingContext Context of the at-rule.
 */
template <TokenizerLike<Token> T>
SimpleBlock consumeAtRuleBlock(T& tokenizer, Token&& firstToken, bool grouping, ParseMode mode,
                               ComponentValueParsingContext& parsingContext) {
  if (grouping && parsingContext.canNestRules()) {
    return consumeGroupingBlock(tokenizer, firstToken, parsingContext);
  }
  return consumeSimpleBlock(tokenizer, std::move(firstToken), mode, parsingContext);
}

/// Consume an at-rule, per https://www.w3.org/TR/css-syntax-3/#consume-at-rule
template <TokenizerLike<Token> T>
AtRule consumeAtRule(T& tokenizer, Token::AtKeyword&& atKeyword, ParseMode mode,
                     ComponentValueParsingContext& parsingContext) {
  AtRule result(std::move(atKeyword.value));

  while (!tokenizer.isEOF() && !parsingContext.listBudgetExhausted()) {
    Token token = tokenizer.next();
    if (isEndOfInput(token) || token.template is<Token::Semicolon>()) {
      break;
    }
    if (token.template is<Token::CurlyBracket>()) {
      result.block = consumeAtRuleBlock(tokenizer, std::move(token), isGroupingRule(result.name),
                                        mode, parsingContext);
      break;
    }

    auto component = consumeComponentValue(tokenizer, std::move(token), mode, parsingContext);
    if (mode == ParseMode::Keep && !parsingContext.resourceLimitExceeded()) {
      result.prelude.emplace_back(std::move(component));
    }
  }

  return result;
}

/// Consume an at-rule in a list of declarations. One that is over its limit rejects
/// \p aggregateBudget.
template <TokenizerLike<Token> T>
AtRule consumeAtRule(T& tokenizer, Token::AtKeyword&& atKeyword, ParseMode mode,
                     ComponentValueParsingBudget* aggregateBudget) {
  ComponentValueParsingContext parsingContext(aggregateBudget);
  return consumeAtRule(tokenizer, std::move(atKeyword), mode, parsingContext);
}

}  // namespace donner::css::parser::details
