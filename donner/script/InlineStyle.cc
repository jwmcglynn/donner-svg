#include "donner/script/InlineStyle.h"

#include <algorithm>
#include <map>
#include <span>
#include <utility>

#include "donner/base/RcString.h"
#include "donner/css/CSS.h"
#include "donner/css/Serialize.h"
#include "donner/css/VariableSubstitution.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/properties/PropertySerialization.h"

namespace donner::script {

namespace {

std::uint64_t& NameComparisons() {
  thread_local std::uint64_t comparisons = 0;
  return comparisons;
}

/// Alphabetical order of names, which counts the comparisons.
struct NameOrder {
  bool operator()(std::string_view a, std::string_view b) const {
    ++NameComparisons();
    return a < b;
  }
};

/// Get the properties that \p shorthand sets. This reads the whole name, and counts as one
/// comparison.
std::span<const std::string_view> LonghandsOf(std::string_view shorthand) {
  ++NameComparisons();
  return svg::PropertyRegistry::longhandsOf(shorthand);
}

/// Whether \p longhands contains \p name.
bool ContainsName(std::span<const std::string_view> longhands, std::string_view name) {
  return std::ranges::find(longhands, name) != longhands.end();
}

/// Whether \p value cannot be in a declaration of any property, not even inside a function or
/// block.
bool IsInvalidEverywhere(const css::ComponentValue& value) {
  using css::Token;
  if (value.is<css::Function>()) {
    return std::ranges::any_of(value.get<css::Function>().values, IsInvalidEverywhere);
  }
  if (value.is<css::SimpleBlock>()) {
    return std::ranges::any_of(value.get<css::SimpleBlock>().values, IsInvalidEverywhere);
  }
  // SPEC: CSS Syntax 3, section 8.2, `<declaration-value>`.
  return value.isToken<Token::BadString>() || value.isToken<Token::BadUrl>() ||
         value.isToken<Token::CloseParenthesis>() || value.isToken<Token::CloseSquareBracket>() ||
         value.isToken<Token::CloseCurlyBracket>();
}

/// Whether Donner accepts the declaration. Some of its parsers accept an empty list, which is not a
/// value of the property.
bool IsSupported(const css::Declaration& declaration) {
  // SPEC: CSS Custom Properties, section 2.2: a custom property can have an empty value.
  const bool canBeEmpty = std::string_view(declaration.name).starts_with("--");
  return (canBeEmpty || !declaration.values.empty()) &&
         std::ranges::none_of(declaration.values, IsInvalidEverywhere) &&
         svg::PropertyRegistry::supportsDeclaration(declaration);
}

/// Whether \p value cannot be in a declaration, except inside a function or block.
bool IsInvalidAtTopLevel(const css::ComponentValue& value) {
  // SPEC: CSS Syntax 3, section 8.2, `<declaration-value>`.
  const auto* delim = value.tryGetToken<css::Token::Delim>();
  return value.isToken<css::Token::Semicolon>() || (delim != nullptr && delim->value == '!');
}

/// Whether `CSS.supports()` is true for the declaration. PropertyRegistry keeps a custom property
/// without looking at its value, so this function does.
bool IsSupportedForScripts(const css::Declaration& declaration) {
  return declaration.variableReferences != css::VariableReferences::Invalid &&
         std::ranges::none_of(declaration.values, IsInvalidAtTopLevel) && IsSupported(declaration);
}

/// Whether a declaration counts. A property that Donner does not know stays, because it can matter
/// to other programs that read the document.
bool IsKept(const css::Declaration& declaration, InlineStyle::Origin origin) {
  if (std::ranges::any_of(declaration.values, IsInvalidEverywhere)) {
    return false;
  }
  if (!svg::PropertyRegistry::isSupportedPropertyName(declaration.name)) {
    return true;
  }
  return origin == InlineStyle::Origin::StyleSheet
             ? IsSupported(declaration)
             : !declaration.values.empty() &&
                   svg::PropertyRegistry::supportsStyleAttributeDeclaration(declaration);
}

}  // namespace

InlineStyle::InlineStyle(std::string_view text, Origin origin) {
  std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(text);
  // INVARIANT: The time limit of a script cannot interrupt this function. A script chooses the
  // names, so a hash table could still need quadratic time.
  std::map<RcString, const css::Declaration*, NameOrder> applying;
  for (const css::Declaration& declaration : parsed) {
    if (!IsKept(declaration, origin)) {
      continue;
    }
    const auto [it, isNew] = applying.try_emplace(declaration.name, &declaration);
    if (!isNew && (declaration.important || !it->second->important)) {
      it->second = &declaration;
    }
  }
  for (css::Declaration& declaration : parsed) {
    const auto it = applying.find(declaration.name);
    if (it != applying.end() && it->second == &declaration) {
      declarations_.push_back(std::move(declaration));
    }
  }
}

const css::Declaration* InlineStyle::find(std::string_view name) const {
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  const auto it = std::ranges::find(declarations_, normalized, &css::Declaration::name);
  return it != declarations_.end() ? &*it : nullptr;
}

std::string InlineStyle::valueOf(std::string_view name) const {
  const css::Declaration* declaration = find(name);
  return declaration != nullptr ? svg::SerializePropertyValue(*declaration) : std::string();
}

bool InlineStyle::set(std::string_view name, std::string_view value, bool isImportant) {
  // SPEC: CSSOM, section 6.6.1, setProperty(): the empty string removes the property. A value of
  // spaces does not.
  if (value.empty()) {
    return remove(name);
  }
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  // INVARIANT: The value must not end its declaration, or have a priority of its own. Otherwise the
  // priority that is added here does not belong to it.
  const std::string text =
      std::string(std::string_view(normalized)) + ":" + std::string(value) + " !important";
  std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(text);
  if (parsed.size() != 1 || parsed.front().name != normalized || !parsed.front().important ||
      !IsSupported(parsed.front())) {
    return false;
  }
  css::Declaration declaration = std::move(parsed.front());
  declaration.important = isImportant;
  // SPEC: CSSOM, section 6.6.1, setProperty(): a shorthand sets each of its longhands, and the new
  // value applies.
  // INVARIANT: Here and in remove(), look up the name only once and not for each declaration. A
  // script chooses it, and the time limit cannot interrupt these functions.
  const std::span<const std::string_view> longhands = LonghandsOf(normalized);
  std::erase_if(declarations_, [longhands](const css::Declaration& other) {
    return ContainsName(longhands, other.name);
  });
  const auto it = std::ranges::find(declarations_, normalized, &css::Declaration::name);
  const bool isReset = std::any_of(it, declarations_.end(), [&normalized](const auto& later) {
    return ContainsName(LonghandsOf(later.name), normalized);
  });
  if (it != declarations_.end() && !isReset) {
    *it = std::move(declaration);
    return true;
  }
  if (it != declarations_.end()) {
    declarations_.erase(it);
  }
  declarations_.push_back(std::move(declaration));
  return true;
}

bool InlineStyle::remove(std::string_view name) {
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  const std::span<const std::string_view> longhands = LonghandsOf(normalized);
  return std::erase_if(declarations_, [&normalized, longhands](const css::Declaration& other) {
           return other.name == normalized || ContainsName(longhands, other.name);
         }) != 0;
}

std::uint64_t InlineStyle::NameComparisonsForTesting() {
  return NameComparisons();
}

std::string InlineStyle::toText() const {
  std::string result;
  for (const css::Declaration& declaration : declarations_) {
    if (!result.empty()) {
      result += ' ';
    }
    result += css::SerializeIdentifier(declaration.name);
    result += ": " + svg::SerializePropertyValue(declaration);
    result += declaration.important ? " !important;" : ";";
  }
  return result;
}

bool SupportsProperty(std::string_view name, std::string_view value) {
  std::optional<std::vector<css::ComponentValue>> values = css::CSS::ParseValue(value);
  if (!values) {
    return false;
  }
  css::Declaration declaration(css::NormalizePropertyName(RcString(name)), std::move(*values));
  declaration.variableReferences = css::InspectVariableReferences(declaration.values);
  return IsSupportedForScripts(declaration);
}

bool SupportsCondition(std::string_view condition) {
  // SPEC: CSS Conditional Rules 3, section 7.5, supports(conditionText): if the text is not true,
  // it can still be true in parentheses. Then it can be a declaration.
  return css::CSS::EvaluateSupportsCondition(condition, &IsSupportedForScripts).value_or(false) ||
         css::CSS::EvaluateSupportsCondition("(" + std::string(condition) + ")",
                                             &IsSupportedForScripts)
             .value_or(false);
}

std::string ScriptNameOfProperty(std::string_view name) {
  std::string result;
  bool isStartOfWord = false;
  for (const char c : name) {
    if (c == '-') {
      isStartOfWord = !result.empty();
      continue;
    }
    result += isStartOfWord && c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    isStartOfWord = false;
  }
  return result;
}

}  // namespace donner::script
