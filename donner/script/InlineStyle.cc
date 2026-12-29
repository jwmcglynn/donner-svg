#include "donner/script/InlineStyle.h"

#include <algorithm>
#include <map>
#include <utility>

#include "donner/css/CSS.h"
#include "donner/css/Declaration.h"
#include "donner/css/Serialize.h"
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

InlineStyle::Declaration FromCss(const css::Declaration& declaration) {
  return {declaration.name, svg::SerializePropertyValue(declaration), declaration.important};
}

/// Whether Donner accepts the declaration. Some of its parsers accept an empty list, which is not a
/// value of the property.
bool IsSupported(const css::Declaration& declaration) {
  // SPEC: CSS Custom Properties, section 2.2: a custom property can have an empty value.
  const bool canBeEmpty = std::string_view(declaration.name).starts_with("--");
  return (canBeEmpty || !declaration.values.empty()) &&
         svg::PropertyRegistry::supportsDeclaration(declaration);
}

/// Whether a declaration of the attribute counts. A property that Donner does not know stays,
/// because it can matter to other programs that read the document.
bool IsKept(const css::Declaration& declaration) {
  return !svg::PropertyRegistry::isSupportedPropertyName(declaration.name) ||
         (!declaration.values.empty() &&
          svg::PropertyRegistry::supportsStyleAttributeDeclaration(declaration));
}

}  // namespace

InlineStyle::InlineStyle(std::string_view attribute) {
  const std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(attribute);
  // INVARIANT: The time limit of a script cannot interrupt this function. A script chooses the
  // names, so a hash table could still need quadratic time.
  std::map<std::string_view, const css::Declaration*, NameOrder> applying;
  for (const css::Declaration& declaration : parsed) {
    if (!IsKept(declaration)) {
      continue;
    }
    const auto [it, isNew] = applying.try_emplace(declaration.name, &declaration);
    if (!isNew && (declaration.important || !it->second->important)) {
      it->second = &declaration;
    }
  }
  for (const css::Declaration& declaration : parsed) {
    const auto it = applying.find(declaration.name);
    if (it != applying.end() && it->second == &declaration) {
      const auto withUnit = svg::PropertyRegistry::withStyleAttributeUnit(declaration);
      declarations_.push_back(FromCss(withUnit ? *withUnit : declaration));
    }
  }
}

const InlineStyle::Declaration* InlineStyle::find(std::string_view name) const {
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  const auto it = std::ranges::find(declarations_, normalized, &Declaration::name);
  return it != declarations_.end() ? &*it : nullptr;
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
  const std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(text);
  if (parsed.size() != 1 || parsed.front().name != normalized || !parsed.front().important ||
      !IsSupported(parsed.front())) {
    return false;
  }
  Declaration declaration = FromCss(parsed.front());
  declaration.isImportant = isImportant;
  const auto it = std::ranges::find(declarations_, normalized, &Declaration::name);
  if (it != declarations_.end()) {
    *it = std::move(declaration);
  } else {
    declarations_.push_back(std::move(declaration));
  }
  return true;
}

bool InlineStyle::remove(std::string_view name) {
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  return std::erase_if(declarations_, [&normalized](const Declaration& declaration) {
           return declaration.name == normalized;
         }) != 0;
}

std::uint64_t InlineStyle::NameComparisonsForTesting() {
  return NameComparisons();
}

std::string InlineStyle::toText() const {
  std::string result;
  for (const Declaration& declaration : declarations_) {
    if (!result.empty()) {
      result += ' ';
    }
    result += css::SerializeIdentifier(declaration.name);
    result += ": " + declaration.text + (declaration.isImportant ? " !important;" : ";");
  }
  return result;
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
