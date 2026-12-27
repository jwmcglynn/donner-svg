#include "donner/svg/components/accessibility/ElementSemantics.h"

#include <algorithm>
#include <cstddef>
#include <limits>

#include "donner/base/StringUtils.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/HyperlinkComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"

namespace donner::svg::components {

namespace {

using donner::components::AttributesComponent;
using donner::components::TreeComponent;

/// Order of preference between elements in different languages; the lowest rank is the best.
using LanguageRank = std::pair<std::size_t, std::size_t>;

/// Rank of an element in a language that the user does not list.
constexpr LanguageRank kOtherLanguage = {std::numeric_limits<std::size_t>::max(), 1};

/// Rank of an element that declares no language, or the empty one.
constexpr LanguageRank kNoLanguage = {std::numeric_limits<std::size_t>::max(), 0};

bool IsLanguagePrefix(std::string_view prefix, std::string_view tag) {
  return tag.size() > prefix.size() && tag[prefix.size()] == '-' && tag.starts_with(prefix);
}

/**
 * Rank a language: first by the position in the list of the user, then exact matches before more
 * specific and less specific tags.
 */
LanguageRank RankLanguage(std::string_view language, std::span<const RcString> userLanguages) {
  if (language.empty()) {
    return kNoLanguage;
  }
  const std::string tag = StringUtils::ToLowerAscii(language);
  for (std::size_t i = 0; i < userLanguages.size(); ++i) {
    const std::string preferred = StringUtils::ToLowerAscii(userLanguages[i]);
    if (tag == preferred) {
      return {i, 0};
    } else if (IsLanguagePrefix(preferred, tag)) {
      return {i, 1};
    } else if (IsLanguagePrefix(tag, preferred)) {
      return {i, 1 + preferred.size() - tag.size()};
    }
  }
  return kOtherLanguage;
}

/// The language that \p element declares itself. `xml:lang` takes precedence over `lang`.
std::optional<RcString> DeclaredLanguage(EntityHandle element) {
  const auto* attributes = element.try_get<AttributesComponent>();
  if (attributes == nullptr) {
    return std::nullopt;
  }
  const std::optional<RcString> xmlLang =
      attributes->getAttribute(xml::XMLQualifiedNameRef("xml", "lang"));
  return xmlLang ? xmlLang : attributes->getAttribute(xml::XMLQualifiedNameRef("lang"));
}

RcString LanguageOf(EntityHandle element) {
  Registry& registry = *element.registry();
  for (Entity current = element.entity(); current != entt::null;
       current = registry.get<TreeComponent>(current).parent()) {
    if (std::optional<RcString> language = DeclaredLanguage(EntityHandle(registry, current))) {
      return *language;
    }
  }
  return RcString();
}

/// Selects one of several sibling `title` or `desc` elements, see
/// https://www.w3.org/TR/SVG2/struct.html#DescriptionAndTitleElements
class DescriptiveChildSelector {
public:
  explicit DescriptiveChildSelector(std::span<const RcString> userLanguages)
      : userLanguages_(userLanguages) {}

  void add(EntityHandle candidate) {
    const std::string text = FlatString(ReadTextContent(candidate));
    if (text.empty()) {
      return;
    }
    const std::optional<RcString> declared = DeclaredLanguage(candidate);
    const LanguageRank rank =
        RankLanguage(declared ? *declared : inheritedLanguage(candidate), userLanguages_);
    if (element_ == entt::null || rank < rank_) {
      element_ = candidate.entity();
      text_ = RcString(text);
      rank_ = rank;
    }
  }

  Entity element() const { return element_; }
  const RcString& text() const UTILS_LIFETIME_BOUND { return text_; }

private:
  const RcString& inheritedLanguage(EntityHandle candidate) {
    if (!inheritedLanguage_) {
      inheritedLanguage_ =
          LanguageOf(EntityHandle(*candidate.registry(), candidate.get<TreeComponent>().parent()));
    }
    return *inheritedLanguage_;
  }

  std::span<const RcString> userLanguages_;
  std::optional<RcString> inheritedLanguage_;
  Entity element_ = entt::null;
  RcString text_;
  LanguageRank rank_ = kOtherLanguage;
};

/// Parses an integer as HTML does, which ignores what follows the digits.
TabIndex ParseTabIndex(std::string_view value) {
  value = StringUtils::TrimWhitespace(value);
  const bool negative = value.starts_with('-');
  if (negative || value.starts_with('+')) {
    value.remove_prefix(1);
  }
  const std::string_view digits = value.substr(0, value.find_first_not_of("0123456789"));
  if (digits.empty()) {
    return TabIndex::None;
  }
  const bool isZero = digits.find_first_not_of('0') == std::string_view::npos;
  return negative && !isZero ? TabIndex::Negative : TabIndex::NonNegative;
}

void ParseRole(std::string_view value, ElementSemantics& result) {
  for (const std::string_view token : StringUtils::SplitAsciiWhitespace(value)) {
    if (token == "none" || token == "presentation") {
      result.presentational = true;
      return;
    }
    const std::optional<AccessibilityRole> role = ParseAccessibilityRole(token);
    if (role == AccessibilityRole::Form || role == AccessibilityRole::Region) {
      if (!result.roleIfNamed) {
        result.roleIfNamed = role;
      }
    } else if (role) {
      result.role = role;
      return;
    }
  }
}

void ReadAttributes(EntityHandle element, ElementSemantics& result) {
  const auto* attributes = element.try_get<AttributesComponent>();
  if (attributes == nullptr) {
    return;
  }

  attributes->forEachAttributeName([&](const xml::XMLQualifiedNameRef& name) {
    if (!name.namespacePrefix.empty()) {
      return;
    }
    if (const std::optional<AriaAttribute> attribute = ParseAriaAttribute(name.name)) {
      const RcString value = attributes->getAttribute(name).value_or(RcString());
      if (!StringUtils::TrimWhitespace(value).empty()) {
        result.aria.emplace_back(*attribute, value);
      }
    }
  });
  std::ranges::sort(result.aria, {}, &std::pair<AriaAttribute, RcString>::first);

  if (const std::optional<RcString> role = attributes->getAttribute("role")) {
    ParseRole(*role, result);
  }
  if (const std::optional<RcString> tabIndex = attributes->getAttribute("tabindex")) {
    result.tabIndex = ParseTabIndex(*tabIndex);
  }
  if (result.link) {
    if (const std::optional<RcString> title = xml::components::FindXLinkAttribute(
            *element.registry(), element.entity(), *attributes, "title")) {
      result.linkTitle = RcString(FlatString(*title));
    }
  }
}

}  // namespace

const RcString* ElementSemantics::find(AriaAttribute attribute) const {
  const auto it =
      std::ranges::lower_bound(aria, attribute, {}, &std::pair<AriaAttribute, RcString>::first);
  return it != aria.end() && it->first == attribute ? &it->second : nullptr;
}

bool ElementSemantics::overridesPresentationalRole() const {
  return isFocusable() || std::ranges::any_of(aria, [](const auto& entry) {
           return kGlobalAriaAttributes.contains(entry.first) &&
                  !(entry.first == AriaAttribute::Hidden && entry.second == "true");
         });
}

ElementSemantics ReadElementSemantics(EntityHandle element,
                                      std::span<const RcString> userLanguages) {
  ElementSemantics result;
  const auto* hyperlink = element.try_get<HyperlinkComponent>();
  result.link = hyperlink != nullptr && !hyperlink->href.empty();
  ReadAttributes(element, result);

  DescriptiveChildSelector titles(userLanguages);
  DescriptiveChildSelector descriptions(userLanguages);
  donner::components::ForAllChildren(element, [&](EntityHandle child) {
    const auto* type = child.try_get<ElementTypeComponent>();
    if (type == nullptr || child.all_of<ShadowEntityComponent>()) {
      return;
    }
    if (type->type() == ElementType::Title) {
      titles.add(child);
    } else if (type->type() == ElementType::Desc) {
      descriptions.add(child);
    }
  });
  result.titleElement = titles.element();
  result.title = titles.text();
  result.description = descriptions.text();
  return result;
}

void AppendCollapsed(std::string& out, std::string_view text) {
  for (const char ch : text) {
    if (!StringUtils::IsAsciiWhitespace(ch)) {
      out.push_back(ch);
    } else if (!out.empty() && out.back() != ' ') {
      out.push_back(' ');
    }
  }
}

std::string FlatString(std::string_view text) {
  std::string result;
  AppendCollapsed(result, text);
  if (result.ends_with(' ')) {
    result.pop_back();
  }
  return result;
}

}  // namespace donner::svg::components
