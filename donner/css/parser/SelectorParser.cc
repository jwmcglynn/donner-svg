#include "donner/css/parser/SelectorParser.h"

#include "donner/base/Utils.h"
#include "donner/css/Selector.h"
#include "donner/css/parser/AnbMicrosyntaxParser.h"
#include "donner/css/parser/details/ComponentValueParser.h"
#include "donner/css/parser/details/ComponentValueStream.h"
#include "donner/css/parser/details/Tokenizer.h"

namespace donner::css::parser {

namespace {

/// Returns true for the bytes `std::isprint` accepts in the "C" locale, in any process locale.
bool IsAsciiPrintable(char ch) {
  return ch >= 0x20 && ch < 0x7F;
}

}  // namespace

/**
 * Additional constraints that can be added to a \ref CompoundSelector, such as matching an ID,
 * class, or attribute.
 */
using SubclassSelector =
    std::variant<IdSelector, ClassSelector, PseudoClassSelector, AttributeSelector>;

/**
 * An+B microsyntax value with an optional selector, for pseudo-class selectors such as
 *`:nth-child(An+B of S)`.
 */
struct AnbValueAndSelector {
  AnbValue value;                      //!< The An+B value.
  std::unique_ptr<Selector> selector;  //!< The optional selector.
};

/**
 * Implementation for \ref SelectorParser. Each `handle` method parses the production it is named
 * after, from https://www.w3.org/TR/selectors-4/#grammar, and also skips the whitespace that the
 * grammar allows.
 *
 * Usage:
 * ```
 * SelectorParserImpl parser(components);
 * auto maybeSelector = parser.parse();
 * ```
 */
class SelectorParserImpl {
public:
  /**
   * Construct a new SelectorParserImpl over a list of \ref ComponentValue.
   * @param components Tokenized selector input.
   * @param insideHas Whether this input is nested inside a :has() argument.
   */
  SelectorParserImpl(std::span<const ComponentValue> components, bool insideHas = false)
      : stream_(components), insideHas_(insideHas) {}

  /**
   * Parse the selector list.
   * @param relative Allow a leading combinator in each list entry.
   */
  ParseResult<Selector> parse(bool relative = false) {
    auto maybeSelector = handleComplexSelectorList(relative);
    if (!maybeSelector) {
      assert(error_.has_value());
      return std::move(error_.value());
    }

    return std::move(maybeSelector.value());
  }

  /**
   * Parse a An+B microsyntax type suffix, in form of "of S", where S is a selector.
   */
  ParseResult<Selector> parseMicrosyntaxTypeSuffix() {
    auto maybeSelector = handleMicrosyntaxTypeSuffix();
    if (!maybeSelector) {
      assert(error_.has_value());
      return std::move(error_.value());
    }

    return std::move(maybeSelector.value());
  }

  /**
   * Parse a forgiving selector list, a list of selectors separated by commas
   * with invalid selectors removed.
   *
   * @see https://www.w3.org/TR/selectors-4/#parse-as-a-forgiving-selector-list
   */
  Selector parseForgivingSelectorList() {
    bool first = true;
    Selector result;

    skipWhitespace();

    while (!isEOF()) {
      if (first) {
        first = false;
      } else {
        expectAndConsumeToken<Token::Comma>();
      }

      skipWhitespace();

      if (auto complexSelector = handleComplexSelector()) {
        if (complexSelector->isValid() &&
            complexSelector->pseudoElement() == PseudoElementKind::None) {
          result.entries.emplace_back(std::move(*complexSelector));
        }
      } else {
        while (!isEOF() && !nextTokenIs<Token::Comma>()) {
          advance();
        }
      }
    }

    return result;
  }

  /**
   * Parse a forgiving relative selector list, a list of selectors separated by commas
   * with invalid selectors removed. This differs from parseForgivingSelectorList in that
   * it allows a combinator prefix to be set, such as `> div`.
   *
   * @see https://www.w3.org/TR/selectors-4/#forgiving-selector
   * @see https://www.w3.org/TR/selectors-4/#parse-relative-selector
   */
  Selector parseForgivingRelativeSelectorList() {
    bool first = true;
    Selector result;

    skipWhitespace();

    while (!isEOF()) {
      if (first) {
        first = false;
      } else {
        expectAndConsumeToken<Token::Comma>();
      }

      skipWhitespace();

      if (auto relativeSelector = handleRelativeSelector()) {
        if (relativeSelector->isValid() &&
            relativeSelector->pseudoElement() == PseudoElementKind::None) {
          result.entries.emplace_back(std::move(*relativeSelector));
        }
      } else {
        while (!isEOF() && !nextTokenIs<Token::Comma>()) {
          advance();
        }
      }
    }

    return result;
  }

private:
  std::optional<Selector> handleComplexSelectorList(bool relative = false) {
    skipWhitespace();

    if (isEOF()) {
      setError("No selectors found");
      return std::nullopt;
    }

    Selector result;
    if (auto complexSelector = relative ? handleRelativeSelector() : handleComplexSelector()) {
      result.entries.emplace_back(std::move(*complexSelector));
    } else {
      return std::nullopt;
    }

    while (!isEOF()) {
      skipWhitespace();
      expectAndConsumeToken<Token::Comma>();
      skipWhitespace();

      if (auto complexSelector = relative ? handleRelativeSelector() : handleComplexSelector()) {
        result.entries.emplace_back(std::move(*complexSelector));
      } else {
        return std::nullopt;
      }
    }

    return result;
  }

  std::optional<Selector> handleMicrosyntaxTypeSuffix() {
    skipWhitespace();

    if (const Token* token = next<Token>()) {
      if (token->is<Token::Ident>() && token->get<Token::Ident>().value.equalsLowercase("of")) {
        advance();
      } else {
        setError("Expected 'of' keyword");
        return std::nullopt;
      }
    }

    skipWhitespace();

    auto parsed = handleComplexSelectorList();
    if (!parsed) {
      return std::nullopt;
    }
    Selector selector = std::move(*parsed);

    skipWhitespace();

    if (isEOF()) {
      return std::move(selector);
    } else {
      setError("Expected end of microsyntax type suffix");
      return std::nullopt;
    }
  }

  std::optional<ComplexSelector> handleComplexSelector() {
    ComplexSelector result;
    if (auto maybeCompoundSelector = handleCompoundSelector()) {
      result.entries.push_back({Combinator::Descendant, *maybeCompoundSelector});
    } else {
      return std::nullopt;
    }

    skipWhitespace();

    // INVARIANT: Look for a comma or the end again after the whitespace. It is a descendant
    // combinator only when a compound selector follows, so "one two" is one selector but "one ,
    // two" is two.
    while (!isEOF()) {
      if (nextTokenIs<Token::Whitespace>()) {
        advance();
      }

      if (isEOF() || nextTokenIs<Token::Comma>()) {
        break;
      }

      const auto maybeCombinator = handleCombinator();
      const Combinator combinator = maybeCombinator.value_or(Combinator::Descendant);

      skipWhitespace();

      if (auto maybeCompoundSelector = handleCompoundSelector()) {
        result.entries.push_back({combinator, *maybeCompoundSelector});
      } else {
        return std::nullopt;
      }
    }

    return result;
  }

  std::optional<ComplexSelector> handleRelativeSelector() {
    const auto maybeCombinator = handleCombinator();
    const Combinator combinator = maybeCombinator.value_or(Combinator::Descendant);

    skipWhitespace();

    std::optional<ComplexSelector> complexSelector = handleComplexSelector();
    if (complexSelector && !complexSelector->entries.empty()) {
      complexSelector->entries[0].combinator = combinator;
    }

    return complexSelector;
  }

  enum class CompoundEntryStatus { Added, End, Error };

  template <typename T>
  CompoundEntryStatus appendCompoundEntry(CompoundSelector& result, std::optional<T>&& value) {
    if (!value.has_value()) {
      return CompoundEntryStatus::Error;
    }
    result.entries.emplace_back(std::move(value.value()));
    return CompoundEntryStatus::Added;
  }

  CompoundEntryStatus parseCompoundColonEntry(CompoundSelector& result) {
    // SPEC: Selectors 4, section 3.6.1 (Syntax): the CSS Level 1 and 2 pseudo-elements may also be
    // written with one colon. Only `:first-line` and `:first-letter` are accepted here, not
    // `:before` and `:after`.
    if (nextTokenIs<Token::Colon>(1)) {
      return appendCompoundEntry(result, handlePseudoElementSelector());
    }
    if (isLegacySingleColonPseudoElement()) {
      return appendCompoundEntry(result, handleLegacySingleColonPseudoElement());
    }
    return appendCompoundEntry(result, subclassToCompoundEntry(handleSubclassSelector()));
  }

  CompoundEntryStatus parseCompoundDelimEntry(CompoundSelector& result, char delim) {
    if (delim == '|' || delim == '*') {
      return appendCompoundEntry(result, handleTypeSelector());
    }
    if (delim == '.') {
      return appendCompoundEntry(result, subclassToCompoundEntry(handleSubclassSelector()));
    }
    if (delim == '&') {
      advance();
      result.entries.emplace_back(NestingSelector{});
      return CompoundEntryStatus::Added;
    }
    return CompoundEntryStatus::End;
  }

  CompoundEntryStatus parseCompoundSelectorEntry(CompoundSelector& result) {
    if (const Token* token = next<Token>()) {
      if (token->is<Token::Ident>()) {
        return appendCompoundEntry(result, handleTypeSelector());
      }
      if (token->is<Token::Delim>()) {
        return parseCompoundDelimEntry(result, token->get<Token::Delim>().value);
      }
      if (token->is<Token::Colon>()) {
        return parseCompoundColonEntry(result);
      }
      if (token->is<Token::Hash>()) {
        return appendCompoundEntry(result, subclassToCompoundEntry(handleSubclassSelector()));
      }
      return CompoundEntryStatus::End;
    }
    if (nextIs<SimpleBlock>()) {
      return appendCompoundEntry(result, subclassToCompoundEntry(handleSubclassSelector()));
    }
    return CompoundEntryStatus::End;
  }

  std::optional<CompoundSelector> handleCompoundSelector() {
    CompoundSelector result;
    for (bool first = true;; first = false) {
      const CompoundEntryStatus status = parseCompoundSelectorEntry(result);
      if (status == CompoundEntryStatus::Error) {
        return std::nullopt;
      }
      if (status == CompoundEntryStatus::End) {
        if (first) {
          setError("Unexpected token when parsing compound selector");
          return std::nullopt;
        }
        return result;
      }
    }
  }

  std::optional<Combinator> handleCombinator() {
    if (const Token* token = next<Token>(); token && token->is<Token::Delim>()) {
      const Token::Delim& delim = token->get<Token::Delim>();
      switch (delim.value) {
        case '>': {
          advance();
          return Combinator::Child;
        }
        case '+': {
          advance();
          return Combinator::NextSibling;
        }
        case '~': {
          advance();
          return Combinator::SubsequentSibling;
        }
        case '|': {
          if (const Token* second = next<Token>(1);
              second && second->is<Token::Delim>() && second->get<Token::Delim>().value == '|') {
            advance(2);
            return Combinator::Column;
          }
        }
        default: break;
      }
    }

    return std::nullopt;
  }

  static TypeNamespaceMatch ResolveTypeNamespaceMatch(bool hasExplicitEmptyPrefix,
                                                      std::string_view namespacePrefix) {
    return hasExplicitEmptyPrefix ? TypeNamespaceMatch::None
                                  : TypeSelector::DeriveNamespaceMatch(namespacePrefix);
  }

  /**
   * Parse `<ns-prefix> '*'` or `<wq-name>`, whichever \p token starts.
   *
   * @param token The next token, which starts the type selector.
   * @param prefixLength Number of tokens that a namespace prefix starting at \p token would have.
   */
  std::optional<TypeSelector> handleTypeSelectorWithPrefix(const Token& token,
                                                           size_t prefixLength) {
    if (!nextTokenIs<Token::Whitespace>(1) && nextDelimIs('*', prefixLength)) {
      auto maybeNsPrefix = handleNsPrefix();
      if (maybeNsPrefix.has_value()) {
        expectAndConsumeDelim('*');
        const TypeNamespaceMatch namespaceMatch =
            ResolveTypeNamespaceMatch(maybeNsPrefix->empty(), *maybeNsPrefix);
        return TypeSelector{xml::XMLQualifiedName(maybeNsPrefix.value(), "*"), namespaceMatch};
      }
      return std::nullopt;
    }

    const bool hasExplicitEmptyPrefix =
        token.is<Token::Delim>() && token.get<Token::Delim>().value == '|';
    auto maybeWqName = handleWqName();
    if (maybeWqName.has_value()) {
      const TypeNamespaceMatch namespaceMatch =
          ResolveTypeNamespaceMatch(hasExplicitEmptyPrefix, maybeWqName->name.namespacePrefix);
      return TypeSelector{std::move(maybeWqName->name), namespaceMatch};
    }
    return std::nullopt;
  }

  std::optional<TypeSelector> handleTypeSelector() {
    if (const Token* token = next<Token>()) {
      size_t prefixLength = 0;

      if (token->is<Token::Ident>()) {
        prefixLength = 2;
      } else if (token->is<Token::Delim>()) {
        switch (token->get<Token::Delim>().value) {
          case '|': prefixLength = 1; break;
          case '*':
            if (nextDelimIs('|', 1)) {
              prefixLength = 2;
            } else {
              advance();
              return TypeSelector{xml::XMLQualifiedName{"*"}};
            }
            break;
          default: break;
        }
      }

      if (prefixLength > 0) {
        return handleTypeSelectorWithPrefix(*token, prefixLength);
      }
    }

    return std::nullopt;
  }

  std::optional<AnbValueAndSelector> parseAnbArgumentsIfNeeded(
      const PseudoClassSelector& pseudoClass) {
    if (!pseudoClass.argsIfFunction) {
      return std::nullopt;
    }

    const bool anbSupported = pseudoClass.ident.equalsLowercase("nth-of-type") ||
                              pseudoClass.ident.equalsLowercase("nth-last-of-type");
    const bool anbSupportedWithOptionalSelector =
        pseudoClass.ident.equalsLowercase("nth-child") ||
        pseudoClass.ident.equalsLowercase("nth-last-child");
    if (!anbSupported && !anbSupportedWithOptionalSelector) {
      return std::nullopt;
    }

    ParseResult<AnbMicrosyntaxParser::Result> anbParseResult =
        AnbMicrosyntaxParser::Parse(pseudoClass.argsIfFunction.value());
    if (anbParseResult.hasError()) {
      addWarning("Failed to parse An+B microsyntax for pseudo-class :" + pseudoClass.ident + ", " +
                 anbParseResult.error().reason);
      return std::nullopt;
    }

    const auto& anbResult = anbParseResult.result();

    if (anbResult.remainingComponents.empty()) {
      return AnbValueAndSelector{anbResult.value, nullptr};
    } else if (anbSupportedWithOptionalSelector) {
      SelectorParserImpl parser(anbResult.remainingComponents, insideHas_);

      ParseResult<Selector> selectorResult = parser.parseMicrosyntaxTypeSuffix();
      if (selectorResult.hasError()) {
        addWarning("Invalid selector in :" + pseudoClass.ident + ", " +
                   selectorResult.error().reason);
        return std::nullopt;
      }

      return AnbValueAndSelector{anbResult.value,
                                 std::make_unique<Selector>(std::move(selectorResult.result()))};
    } else {
      addWarning(std::string("Extra components found in An+B microsyntax for pseudo-class :") +
                 pseudoClass.ident);
      return std::nullopt;
    }

    UTILS_UNREACHABLE();  // LCOV_EXCL_LINE: All cases should be handled above.
  }

  std::unique_ptr<Selector> parseSelectorIfNeeded(const PseudoClassSelector& pseudoClass) {
    if (!pseudoClass.argsIfFunction) {
      return nullptr;
    }

    auto unwrap = [&pseudoClass,
                   this](ParseResult<Selector>&& selectorResult) -> std::unique_ptr<Selector> {
      if (selectorResult.hasError()) {
        addWarning(std::string("Failed to parse selector in pseudo-class :") + pseudoClass.ident);
        return nullptr;
      }

      return std::make_unique<Selector>(std::move(selectorResult).result());
    };

    SelectorParserImpl parser(pseudoClass.argsIfFunction.value(),
                              insideHas_ || pseudoClass.ident.equalsLowercase("has"));
    if (pseudoClass.ident.equalsLowercase("is") || pseudoClass.ident.equalsLowercase("where")) {
      return unwrap(parser.parseForgivingSelectorList());
    } else if (pseudoClass.ident.equalsLowercase("not")) {
      return unwrap(parser.parse());
    } else if (pseudoClass.ident.equalsLowercase("has")) {
      return unwrap(parser.parse(/*relative=*/true));
    } else {
      return nullptr;
    }
  }

  std::vector<RcString> parseLangArgumentsIfNeeded(const PseudoClassSelector& pseudoClass) {
    if (!pseudoClass.argsIfFunction || !pseudoClass.ident.equalsLowercase("lang")) {
      return {};
    }

    details::ComponentValueStream stream(pseudoClass.argsIfFunction.value());
    stream.skipWhitespace();
    if (stream.isEOF()) {
      return {};
    }

    std::vector<RcString> ranges;
    while (true) {
      const Token* token = stream.peekAs<Token>();
      if (!token) {
        return {};
      }
      if (token->is<Token::Ident>()) {
        ranges.push_back(token->get<Token::Ident>().value);
      } else if (token->is<Token::String>()) {
        ranges.push_back(token->get<Token::String>().value);
      } else {
        return {};
      }
      stream.advance();
      stream.skipWhitespace();
      if (stream.isEOF()) {
        break;
      }
      if (!stream.peekIsToken<Token::Comma>()) {
        return {};
      }
      stream.advance();
      stream.skipWhitespace();
      if (stream.isEOF()) {
        return {};
      }
    }

    return ranges;
  }

  std::optional<PseudoClassSelector> handleSupportedPseudoClass() {
    auto result = handlePseudoClassSelector();
    if (!result) {
      return std::nullopt;
    }
    PseudoClassSelector& pseudoClass = *result;
    if (insideHas_ && pseudoClass.ident.equalsLowercase("has")) {
      setError("Nested :has() is not allowed");
      return std::nullopt;
    }
    if (auto anbAndSelector = parseAnbArgumentsIfNeeded(pseudoClass)) {
      pseudoClass.anbValueIfAnb = anbAndSelector->value;
      pseudoClass.selector = std::move(anbAndSelector->selector);
    } else if (auto selector = parseSelectorIfNeeded(pseudoClass)) {
      pseudoClass.selector = std::move(selector);
    } else if (auto langRanges = parseLangArgumentsIfNeeded(pseudoClass); !langRanges.empty()) {
      pseudoClass.langRanges = std::move(langRanges);
    }
    if (!pseudoClass.isValid()) {
      setError("Unsupported or invalid pseudo-class :" + pseudoClass.ident);
      return std::nullopt;
    }
    return result;
  }

  std::optional<SubclassSelector> handleSubclassSelector() {
    if (const Token* token = next<Token>()) {
      if (token->is<Token::Hash>()) {
        return handleIdSelector();
      } else if (nextDelimIs('.')) {
        return handleClassSelector();
      } else if (nextTokenIs<Token::Colon>()) {
        if (auto pseudoClass = handleSupportedPseudoClass()) {
          return std::move(*pseudoClass);
        }
        return std::nullopt;
      }
    } else if (nextIs<SimpleBlock>()) {
      return handleAttributeSelector();
    }

    UTILS_UNREACHABLE();  // LCOV_EXCL_LINE: All cases should be handled above.
  }

  bool isLegacySingleColonPseudoElement() const {
    if (const Token* identToken = next<Token>(1); identToken && identToken->is<Token::Ident>()) {
      const RcString& ident = identToken->get<Token::Ident>().value;
      return ident.equalsLowercase("first-line") || ident.equalsLowercase("first-letter");
    }
    return false;
  }

  std::optional<PseudoElementSelector> handleLegacySingleColonPseudoElement() {
    if (insideHas_) {
      setError("Pseudo-elements are not allowed within :has()");
      return std::nullopt;
    }
    if (auto maybePseudoClass = handlePseudoClassSelector()) {
      return PseudoElementSelector(maybePseudoClass.value().ident);
    }
    return std::nullopt;
  }

  std::optional<PseudoElementSelector> handlePseudoElementSelector() {
    if (insideHas_) {
      setError("Pseudo-elements are not allowed within :has()");
      return std::nullopt;
    }
    expectAndConsumeToken<Token::Colon>();

    if (auto maybePseudoClass = handlePseudoClassSelector()) {
      PseudoElementSelector result(maybePseudoClass.value().ident);
      result.argsIfFunction = std::move(maybePseudoClass.value().argsIfFunction);
      return result;
    } else {
      return std::nullopt;
    }
  }

  std::optional<RcString> handleNsPrefix() {
    RcString ns = "";

    if (const Token* token = next<Token>()) {
      if (token->is<Token::Ident>()) {
        ns = token->get<Token::Ident>().value;
        advance();
      } else if (token->is<Token::Delim>() && token->get<Token::Delim>().value == '*') {
        ns = "*";
        advance();
      }
    }

    if (tryConsumeDelim('|')) {
      return ns;
    } else {
      setError("Expected '|' when parsing namespace prefix");
      return std::nullopt;
    }
  }

  std::optional<WqName> handleWqName() {
    static constexpr const char* kInvalidTokenError =
        "Expected ident, '*' or '|' or '*' when parsing name";

    const Token* token = next<Token>();
    if (!token) {
      setError(kInvalidTokenError);
      return std::nullopt;
    }

    const bool isIdent = token->is<Token::Ident>();
    const bool isDelim = token->is<Token::Delim>();

    if (!isIdent && !isDelim) {
      setError(kInvalidTokenError);
      return std::nullopt;
    }

    RcString ns;
    // INVARIANT: `ident|=` is an attribute matcher, not a namespace prefix. Without this check
    // `a[attr|=value]` does not parse.
    if ((isIdent && nextDelimIs('|', 1) && !nextDelimIs('=', 2)) || isDelim) {
      if (isDelim && token->get<Token::Delim>().value != '|' &&
          token->get<Token::Delim>().value != '*') {
        setError(kInvalidTokenError);
        return std::nullopt;
      }

      auto maybeNsPrefix = handleNsPrefix();
      if (!maybeNsPrefix) {
        return std::nullopt;
      }

      ns = std::move(maybeNsPrefix.value());
    }

    if (const Token* secondToken = next<Token>(); secondToken && secondToken->is<Token::Ident>()) {
      advance();
      return WqName{xml::XMLQualifiedName(ns, secondToken->get<Token::Ident>().value)};
    }

    setError(ns.empty() ? "Expected ident when parsing name"
                        : "Expected ident after namespace prefix when parsing name");
    return std::nullopt;
  }

  /// Parse `<id-selector>`. Selectors 4, section 16 (Grammar) requires the hash to be an
  /// identifier. This is not checked, so `#1a` is accepted.
  IdSelector handleIdSelector() {
    assert(nextTokenIs<Token::Hash>());
    IdSelector result{next<Token>()->get<Token::Hash>().name};
    advance();
    return result;
  }

  std::optional<ClassSelector> handleClassSelector() {
    expectAndConsumeDelim('.');
    if (const Token* token = next<Token>()) {
      if (token->is<Token::Ident>()) {
        ClassSelector result{token->get<Token::Ident>().value};
        advance();
        return result;
      }
    }

    setError("Expected ident when parsing class selector");
    return std::nullopt;
  }

  std::optional<PseudoClassSelector> handlePseudoClassSelector() {
    expectAndConsumeToken<Token::Colon>();
    if (const Token* token = next<Token>()) {
      if (token->is<Token::Ident>()) {
        PseudoClassSelector result{token->get<Token::Ident>().value};
        advance();
        return result;
      }
    } else if (nextIs<Function>()) {
      const Function* f = next<Function>();
      assert(f && "Next token must be function");

      PseudoClassSelector result{f->name};
      result.argsIfFunction = f->values;

      advance();
      return std::move(result);
    }

    setError("Expected ident or function after ':' for pseudo class selector");
    return std::nullopt;
  }

  std::optional<AttributeSelector> handleAttributeSelector() {
    const SimpleBlock* block = next<SimpleBlock>();
    assert(block && "The next component must be a SimpleBlock as a precondition");

    if (block->associatedToken != Token::indexOf<Token::SquareBracket>()) {
      setError("Unexpected block type, expected '[' delimeter");
      return std::nullopt;
    }

    SelectorParserImpl subparser(block->values);
    subparser.skipWhitespace();

    std::optional<WqName> wqName = subparser.handleWqName();
    if (!wqName.has_value()) {
      setError("Expected name when parsing attribute selector");
      return std::nullopt;
    }
    subparser.skipWhitespace();

    AttributeSelector result(std::move(wqName.value()));

    if (subparser.isEOF()) {
      advance();
      return std::move(result);
    }

    std::optional<AttrMatcher> maybeAttrMatcher = subparser.handleAttrMatcher();
    if (!maybeAttrMatcher) {
      setError(std::move(subparser).getError().value());
      return std::nullopt;
    }

    AttributeSelector::Matcher matcher;
    matcher.op = maybeAttrMatcher.value();

    subparser.skipWhitespace();

    bool foundValue = false;
    if (const Token* token = subparser.next<Token>(); token) {
      if (token->is<Token::Ident>()) {
        foundValue = true;
        matcher.value = token->get<Token::Ident>().value;
        subparser.advance();
      } else if (token->is<Token::String>()) {
        foundValue = true;
        matcher.value = token->get<Token::String>().value;
        subparser.advance();
      }
    }

    if (!foundValue) {
      subparser.setError(
          "Expected string or ident after matcher ('~=', '|=', '^=', '$=', '*=', or '=')");
      setError(std::move(subparser).getError().value());
      return std::nullopt;
    }

    subparser.skipWhitespace();

    if (const Token* token = subparser.next<Token>(); token) {
      if (token->is<Token::Ident>()) {
        const RcString& value = token->get<Token::Ident>().value;
        if (value.equalsLowercase("i")) {
          matcher.caseInsensitive = true;
          subparser.advance();
        } else if (value.equalsLowercase("s")) {
          matcher.caseInsensitive = false;
          subparser.advance();
        }
      }
    }

    subparser.skipWhitespace();

    if (!subparser.isEOF()) {
      subparser.setError("Expected end of attribute selector, but found more items");
      setError(std::move(subparser).getError().value());
      return std::nullopt;
    }

    advance();

    matcher.prepare();
    result.matcher = std::move(matcher);
    return result;
  }

  std::optional<AttrMatcher> handleAttrMatcher() {
    const auto tokenToAttrMatcher = [](const Token* token) -> std::optional<AttrMatcher> {
      if (token && token->is<Token::Delim>()) {
        switch (token->get<Token::Delim>().value) {
          case '~': return AttrMatcher::Includes;
          case '|': return AttrMatcher::DashMatch;
          case '^': return AttrMatcher::PrefixMatch;
          case '$': return AttrMatcher::SuffixMatch;
          case '*': return AttrMatcher::SubstringMatch;
          case '=': return AttrMatcher::Eq;
          default: return std::nullopt;
        }
      }

      return std::nullopt;
    };

    if (std::optional<AttrMatcher> result = tokenToAttrMatcher(next<Token>())) {
      advance();

      if (result.value() == AttrMatcher::Eq) {
        std::string foundStr;
        if (auto maybeDelim = peekNextDelim()) {
          if (IsAsciiPrintable(maybeDelim.value())) {
            foundStr = " ";
            foundStr[0] = maybeDelim.value();
          } else {
            constexpr char kHexDigits[] = "0123456789abcdef";
            const auto byte = static_cast<unsigned char>(maybeDelim.value());
            foundStr = "<non-printable: 0x";
            foundStr.push_back(kHexDigits[byte >> 4]);
            foundStr.push_back(kHexDigits[byte & 0xF]);
            foundStr.push_back('>');
          }

          setError("Expected ident or string after '=', found '=" + foundStr +
                   "'. Did you mean '~=', '|=', '^=', '$=', or '*='?");
          return std::nullopt;
        }

        return result;
      }

      if (tryConsumeDelim('=')) {
        return result;
      } else {
        setError(
            "Attribute matcher missing '=' at the end, it must be either '~=', '|=', '^=', '$=', "
            "'*=', "
            "or '='");
        return std::nullopt;
      }
    }

    setError("Expected attribute matcher ('~=', '|=', '^=', '$=', '*=', or '=')");
    return std::nullopt;
  }

  std::optional<ParseDiagnostic>&& getError() && { return std::move(error_); }

private:
  bool isEOF() const { return stream_.isEOF(); }

  bool tryConsumeDelim(char value) {
    if (nextDelimIs(value)) {
      advance();
      return true;
    }

    return false;
  }

  template <typename TokenType>
  void expectAndConsumeToken() {
    assert(stream_.peekIsToken<TokenType>() && "Expected token at cursor");
    advance();
  }
  void expectAndConsumeDelim(char value) {
    [[maybe_unused]] const bool didConsumeDelim = tryConsumeDelim(value);
    assert(didConsumeDelim && "Failed to consume delimiter");
  }

  void advance(size_t amount = 1) { stream_.advance(amount); }

  template <typename T>
  const T* next(size_t advance = 0) const {
    return stream_.peekAs<T>(advance);
  }

  template <typename T>
  bool nextIs(size_t advance = 0) const {
    return stream_.peekIs<T>(advance);
  }

  template <typename T>
  bool nextTokenIs(size_t advance = 0) const {
    return stream_.peekIsToken<T>(advance);
  }

  bool nextDelimIs(char value, size_t advance = 0) const {
    return stream_.peekDelimIs(value, advance);
  }

  std::optional<char> peekNextDelim(size_t advance = 0) const { return stream_.peekDelim(advance); }

  void skipWhitespace() { stream_.skipWhitespace(); }

  void setError(std::string reason) {
    error_ = ParseDiagnostic::Error(RcString(reason), stream_.currentOffset());
  }

  void setError(ParseDiagnostic&& error) { error_ = std::move(error); }

  void addWarning(std::string reason) {
    warnings_.push_back(ParseDiagnostic::Error(RcString(reason), stream_.currentOffset()));
  }

  std::optional<CompoundSelector::Entry> subclassToCompoundEntry(
      std::optional<SubclassSelector>&& subclass) {
    if (!subclass) {
      return std::nullopt;
    }

    return std::visit(
        [](auto&& arg) -> CompoundSelector::Entry { return std::forward<decltype(arg)>(arg); },
        std::move(subclass).value());
  }

  details::ComponentValueStream stream_;
  std::optional<ParseDiagnostic> error_;
  std::vector<ParseDiagnostic> warnings_;
  bool insideHas_ = false;
};

ParseResult<Selector> SelectorParser::ParseComponents(std::span<const ComponentValue> components) {
  SelectorParserImpl parser(components);
  return parser.parse();
}

ParseResult<Selector> SelectorParser::ParseRelativeComponents(
    std::span<const ComponentValue> components) {
  SelectorParserImpl parser(components);
  return parser.parse(/*relative=*/true);
}

ParseResult<Selector> SelectorParser::Parse(std::string_view str) {
  details::Tokenizer tokenizer_(str);
  std::vector<ComponentValue> components = details::parseListOfComponentValues(tokenizer_);
  return ParseComponents(components).mapError<Selector>([str](ParseDiagnostic&& err) {
    err.range.start = err.range.start.resolveOffset(str);
    return std::move(err);
  });
}

Selector SelectorParser::ParseForgivingSelectorList(std::span<const ComponentValue> components) {
  SelectorParserImpl parser(components);
  return parser.parseForgivingSelectorList();
}

Selector SelectorParser::ParseForgivingRelativeSelectorList(
    std::span<const ComponentValue> components) {
  SelectorParserImpl parser(components);
  return parser.parseForgivingRelativeSelectorList();
}

}  // namespace donner::css::parser
