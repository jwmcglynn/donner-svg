#include "donner/script/InlineStyle.h"

#include <algorithm>
#include <utility>

#include "donner/base/StringUtils.h"
#include "donner/css/CSS.h"
#include "donner/css/Declaration.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::script {

namespace {

InlineStyle::Declaration FromCss(const css::Declaration& declaration) {
  std::string text;
  for (const css::ComponentValue& value : declaration.values) {
    text += value.toCssText();
  }
  return {declaration.name, std::string(StringUtils::TrimWhitespace(text)), declaration.important};
}

/// Whether a declaration of the attribute counts. A property that Donner does not know stays,
/// because it can matter to other programs that read the document.
bool IsKept(const css::Declaration& declaration) {
  const auto names = svg::PropertyRegistry::propertyNames();
  return std::ranges::find(names, std::string_view(declaration.name)) == names.end() ||
         svg::PropertyRegistry::supportsDeclaration(declaration);
}

}  // namespace

InlineStyle::InlineStyle(std::string_view attribute) {
  for (const css::Declaration& declaration : css::CSS::ParseStyleAttribute(attribute)) {
    if (!IsKept(declaration)) {
      continue;
    }
    const Declaration* existing = find(declaration.name);
    if (existing == nullptr || declaration.important || !existing->isImportant) {
      remove(declaration.name);
      declarations_.push_back(FromCss(declaration));
    }
  }
}

const InlineStyle::Declaration* InlineStyle::find(std::string_view name) const {
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  const auto it = std::ranges::find(declarations_, normalized, &Declaration::name);
  return it != declarations_.end() ? &*it : nullptr;
}

bool InlineStyle::set(std::string_view name, std::string_view value, bool isImportant) {
  if (StringUtils::TrimWhitespace(value).empty()) {
    return remove(name);
  }
  const RcString normalized = css::NormalizePropertyName(RcString(name));
  // INVARIANT: The value must not end its declaration, or have a priority of its own. Otherwise the
  // priority that is added here does not belong to it.
  const std::string text =
      std::string(std::string_view(normalized)) + ":" + std::string(value) + " !important";
  const std::vector<css::Declaration> parsed = css::CSS::ParseStyleAttribute(text);
  if (parsed.size() != 1 || parsed.front().name != normalized || !parsed.front().important ||
      !svg::PropertyRegistry::supportsDeclaration(parsed.front())) {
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

std::string InlineStyle::toText() const {
  std::string result;
  for (const Declaration& declaration : declarations_) {
    if (!result.empty()) {
      result += ' ';
    }
    result += std::string_view(declaration.name);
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
