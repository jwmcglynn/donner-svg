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

/// Most work spent on reading `title` and `desc` elements, see \ref ReadTextContent. Text inside of
/// several of them is read once for each.
constexpr std::size_t kMaximumDescriptiveTextWork = std::size_t{8} << 20;

bool IsLanguagePrefix(std::string_view prefix, std::string_view tag) {
  return tag.size() > prefix.size() && tag[prefix.size()] == '-' && tag.starts_with(prefix);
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

bool IsLink(EntityHandle element) {
  const auto* hyperlink = element.try_get<HyperlinkComponent>();
  return hyperlink != nullptr && !hyperlink->href.empty();
}

TabIndex ReadTabIndex(const AttributesComponent& attributes) {
  const std::optional<RcString> value = attributes.getAttribute("tabindex");
  return value ? ParseTabIndex(*value) : TabIndex::None;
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
  result.tabIndex = ReadTabIndex(*attributes);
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

bool IsFocusable(EntityHandle element) {
  const auto* attributes = element.try_get<AttributesComponent>();
  return IsLink(element) || (attributes != nullptr && ReadTabIndex(*attributes) != TabIndex::None);
}

ElementSemanticsReader::ElementSemanticsReader(std::span<const RcString> userLanguages)
    : remainingTextWork_(kMaximumDescriptiveTextWork) {
  for (const RcString& language : userLanguages) {
    userLanguages_.push_back(StringUtils::ToLowerAscii(language));
  }
}

ElementSemantics ElementSemanticsReader::read(EntityHandle element) {
  ElementSemantics result;
  result.link = IsLink(element);
  ReadAttributes(element, result);

  Selection title;
  Selection description;
  donner::components::ForAllChildren(element, [&](EntityHandle child) {
    const auto* type = child.try_get<ElementTypeComponent>();
    if (type == nullptr || child.all_of<ShadowEntityComponent>()) {
      return;
    }
    if (type->type() == ElementType::Title) {
      select(child, title);
    } else if (type->type() == ElementType::Desc) {
      select(child, description);
    }
  });
  result.titleElement = title.element;
  result.title = title.text;
  result.description = description.text;
  return result;
}

/// See https://www.w3.org/TR/SVG2/struct.html#DescriptionAndTitleElements
void ElementSemanticsReader::select(EntityHandle candidate, Selection& selection) {
  const std::string text = FlatString(ReadTextContent(candidate, &remainingTextWork_));
  if (text.empty()) {
    return;
  }
  const LanguageRank rank = languageRankOf(candidate);
  if (selection.element == entt::null || rank < selection.rank) {
    selection = Selection{.element = candidate.entity(), .text = RcString(text), .rank = rank};
  }
}

/// Ranks the language of an element, which is that of the nearest ancestor if it declares none.
ElementSemanticsReader::LanguageRank ElementSemanticsReader::languageRankOf(EntityHandle element) {
  Registry& registry = *element.registry();
  LanguageRank rank = rankLanguage("");
  std::vector<Entity> visited;
  for (Entity current = element.entity(); current != entt::null;
       current = registry.get<TreeComponent>(current).parent()) {
    if (const auto it = languageRanks_.find(current); it != languageRanks_.end()) {
      rank = it->second;
      break;
    }
    visited.push_back(current);
    if (const std::optional<RcString> language =
            DeclaredLanguage(EntityHandle(registry, current))) {
      rank = rankLanguage(*language);
      break;
    }
  }
  for (const Entity entity : visited) {
    languageRanks_.emplace(entity, rank);
  }
  return rank;
}

/// Ranks a language: first by the position in the list of the user, then exact matches before more
/// specific and less specific tags. No language is better than one that the user does not list.
ElementSemanticsReader::LanguageRank ElementSemanticsReader::rankLanguage(
    std::string_view language) const {
  constexpr std::size_t kNotListed = std::numeric_limits<std::size_t>::max();
  if (language.empty()) {
    return {kNotListed, 0};
  }
  const std::string tag = StringUtils::ToLowerAscii(language);
  for (std::size_t i = 0; i < userLanguages_.size(); ++i) {
    const std::string& preferred = userLanguages_[i];
    if (tag == preferred) {
      return {i, 0};
    } else if (IsLanguagePrefix(preferred, tag)) {
      return {i, 1};
    } else if (IsLanguagePrefix(tag, preferred)) {
      return {i, 1 + preferred.size() - tag.size()};
    }
  }
  return {kNotListed, 1};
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
