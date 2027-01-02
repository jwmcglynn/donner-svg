#pragma once

#include <concepts>
#include <cstddef>
#include <functional>
#include <limits>
#include <span>

#include "donner/css/Declaration.h"
#include "donner/css/Token.h"
#include "donner/css/parser/details/Common.h"
#include "donner/css/parser/details/ComponentValueParser.h"

namespace donner::css::parser::details {

template <typename T, typename U>
concept DecayedSameAs = std::is_same_v<std::decay_t<T>, U>;

template <typename T, typename ItemType>
concept DeclarationTokenizerItem = requires(T t, ParseMode parseMode) {
  { t.value } -> DecayedSameAs<ItemType>;
  { t.offset() } -> std::same_as<FileOffset>;
  { t.asComponentValue(parseMode) } -> std::same_as<ComponentValue>;
};

template <typename T>
concept DeclarationTokenizer = requires(T t) {
  { t.next() } -> DeclarationTokenizerItem<typename T::ItemType>;
  { t.isEOF() } -> std::same_as<bool>;
};

template <TokenizerLike<Token> T>
struct DeclarationTokenTokenizer {
  struct Item {
    Token value;
    std::reference_wrapper<T> tokenizer;
    ComponentValueParsingBudget* aggregateBudget = nullptr;

    Item(Token&& value, T& tokenizer, ComponentValueParsingBudget* aggregateBudget)
        : value(std::move(value)), tokenizer(tokenizer), aggregateBudget(aggregateBudget) {}

    Item(Item&&) noexcept = default;
    Item& operator=(Item&&) noexcept = default;

    Item(const Item& other) = default;
    Item& operator=(const Item& other) = default;

    template <typename TokenType>
    bool isToken() const {
      return value.is<TokenType>();
    }

    FileOffset offset() const { return value.offset(); }

    ComponentValue asComponentValue(ParseMode parseMode = ParseMode::Keep) {
      ComponentValueParsingContext parsingContext(aggregateBudget);
      return consumeComponentValue(tokenizer.get(), std::move(value), parseMode, parsingContext);
    }
  };

  using ItemType = Token;

  explicit DeclarationTokenTokenizer(T& tokenizer,
                                     ComponentValueParsingBudget* aggregateBudget = nullptr)
      : tokenizer_(tokenizer), aggregateBudget_(aggregateBudget) {}

  bool isEOF() const { return tokenizer_.isEOF(); }
  Item next() { return Item(tokenizer_.next(), tokenizer_, aggregateBudget_); }

private:
  T& tokenizer_;
  ComponentValueParsingBudget* aggregateBudget_ = nullptr;
};

template <TokenizerLike<ComponentValue> T>
struct DeclarationComponentValueTokenizer {
  struct Item {
    ComponentValue value;

    template <typename TokenType>
    bool isToken() const {
      return value.isToken<TokenType>();
    }

    FileOffset offset() const { return value.sourceOffset(); }

    ComponentValue asComponentValue(ParseMode parseMode = ParseMode::Keep) {
      return std::move(value);
    }
  };

  using ItemType = ComponentValue;

  explicit DeclarationComponentValueTokenizer(T& tokenizer) : tokenizer_(tokenizer) {}

  bool isEOF() const { return tokenizer_.isEOF(); }
  Item next() { return Item{tokenizer_.next()}; }

private:
  T& tokenizer_;
};

inline std::size_t RelativeDeclarationOffset(FileOffset name, FileOffset point,
                                             std::size_t width = 0) {
  if (!name.offset || !point.offset || *point.offset < *name.offset ||
      width > std::numeric_limits<std::size_t>::max() - *point.offset) {
    return 0;
  }
  return *point.offset - *name.offset + width;
}

inline void RecordAuthoredComponent(Declaration& declaration, const ComponentValue& component) {
  const auto span = component.authoredRange();
  declaration.authored.end = declaration.authored.end && span
                                 ? RelativeDeclarationOffset(declaration.sourceOffset, span->end)
                                 : 0;
}

inline bool IsBudgetExceeded(const ComponentValueParsingBudget* aggregateBudget) {
  return aggregateBudget != nullptr && aggregateBudget->resourceLimitExceeded();
}

inline std::optional<std::size_t> FindLastNonWhitespaceIndex(std::span<const ComponentValue> values,
                                                             std::size_t limit) {
  while (limit > 0) {
    --limit;
    if (!values[limit].isToken<Token::Whitespace>()) {
      return limit;
    }
  }
  return std::nullopt;
}

inline std::optional<std::size_t> FindImportantBangIndex(std::span<const ComponentValue> values) {
  const auto lastIndex = FindLastNonWhitespaceIndex(values, values.size());
  if (!lastIndex) {
    return std::nullopt;
  }
  const auto* ident = values[*lastIndex].tryGetToken<Token::Ident>();
  if (!ident || !ident->value.equalsLowercase("important")) {
    return std::nullopt;
  }
  const auto bangIndex = FindLastNonWhitespaceIndex(values, *lastIndex);
  if (!bangIndex) {
    return std::nullopt;
  }
  const auto* delim = values[*bangIndex].tryGetToken<Token::Delim>();
  return (delim && delim->value == '!') ? bangIndex : std::nullopt;
}

inline void StripImportantAndTrailingWhitespace(Declaration& declaration) {
  // SPEC: CSS Syntax 3, section 5.5.6 (Consume a declaration): remove a trailing `!` and ASCII
  // case-insensitive `important` (ignoring whitespace between or after them), then trim trailing
  // whitespace.
  if (const auto bangIndex = FindImportantBangIndex(declaration.values)) {
    declaration.important = true;
    declaration.authored.importantStart = RelativeDeclarationOffset(
        declaration.sourceOffset, declaration.values[*bangIndex].sourceOffset());
    declaration.values.erase(declaration.values.begin() + static_cast<std::ptrdiff_t>(*bangIndex),
                             declaration.values.end());
  }

  while (!declaration.values.empty() && declaration.values.back().isToken<Token::Whitespace>()) {
    declaration.values.pop_back();
  }
}

template <DeclarationTokenizer T>
std::optional<std::size_t> ConsumeDeclarationColon(T& tokenizer, const FileOffset& offset) {
  while (!tokenizer.isEOF()) {
    typename T::Item item = tokenizer.next();
    if (item.template isToken<Token::Whitespace>()) {
      continue;
    }
    if (!item.template isToken<Token::Colon>()) {
      return std::nullopt;
    }
    return RelativeDeclarationOffset(offset, item.offset(), 1);
  }
  return std::nullopt;
}

/// Consume a declaration, per https://www.w3.org/TR/css-syntax-3/#consume-declaration
template <DeclarationTokenizer T>
std::optional<Declaration> consumeDeclarationGeneric(
    T& tokenizer, Token::Ident&& ident, const FileOffset& offset,
    ComponentValueParsingBudget* aggregateBudget = nullptr) {
  const std::optional<std::size_t> colonEnd = ConsumeDeclarationColon(tokenizer, offset);
  if (!colonEnd) {
    return std::nullopt;
  }

  Declaration declaration(NormalizePropertyName(std::move(ident.value)), {}, offset);
  declaration.nameSourceByteLength = ident.sourceByteLength;
  declaration.authored.colonEnd = *colonEnd;
  declaration.authored.end = *colonEnd;

  bool hitNonWhitespace = false;
  while (!tokenizer.isEOF()) {
    typename T::Item token = tokenizer.next();
    const bool isWhitespace = token.template isToken<Token::Whitespace>();
    if (isWhitespace && !hitNonWhitespace) {
      continue;
    }
    hitNonWhitespace = true;

    ComponentValue componentValue = token.asComponentValue();
    if (IsBudgetExceeded(aggregateBudget)) {
      return std::nullopt;
    }
    if (!isWhitespace) {
      RecordAuthoredComponent(declaration, componentValue);
    }
    declaration.values.emplace_back(std::move(componentValue));
  }

  StripImportantAndTrailingWhitespace(declaration);

  const FileOffset lastConsumedNonWhitespaceOffset =
      declaration.values.empty() ? offset : declaration.values.back().sourceOffset();
  declaration.sourceRange = SourceRange{offset, lastConsumedNonWhitespaceOffset};
  if (IsBudgetExceeded(aggregateBudget)) {
    return std::nullopt;
  }
  declaration.sourceByteSize = declaration.toCssText().size();
  declaration.variableReferences = InspectVariableReferences(declaration.values);
  return declaration;
}

/// Consume a declaration, per https://www.w3.org/TR/css-syntax-3/#consume-declaration
template <TokenizerLike<Token> T>
std::optional<Declaration> consumeDeclaration(
    T& tokenizer, Token::Ident&& ident, const FileOffset& offset,
    ComponentValueParsingBudget* aggregateBudget = nullptr) {
  DeclarationTokenTokenizer declarationTokenizer(tokenizer, aggregateBudget);
  return consumeDeclarationGeneric(declarationTokenizer, std::move(ident), offset, aggregateBudget);
}

/// Consume a declaration, starting with an partially parsed set of ComponentValues.
template <TokenizerLike<ComponentValue> T>
std::optional<Declaration> consumeDeclaration(T& tokenizer, Token::Ident&& ident,
                                              const FileOffset& offset) {
  DeclarationComponentValueTokenizer declarationTokenizer(tokenizer);
  return consumeDeclarationGeneric(declarationTokenizer, std::move(ident), offset);
}

}  // namespace donner::css::parser::details
