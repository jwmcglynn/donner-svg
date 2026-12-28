#include "donner/svg/core/AccessibilityRole.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include "donner/base/Utils.h"

namespace donner::svg {

namespace {

/// Token of each WAI-ARIA role, in the order of \ref AccessibilityRole, which is alphabetical.
constexpr auto kRoleTokens = std::to_array<std::string_view>({
    "alert",
    "alertdialog",
    "application",
    "article",
    "banner",
    "blockquote",
    "button",
    "caption",
    "cell",
    "checkbox",
    "code",
    "columnheader",
    "combobox",
    "complementary",
    "contentinfo",
    "definition",
    "deletion",
    "dialog",
    "directory",
    "document",
    "emphasis",
    "feed",
    "figure",
    "form",
    "generic",
    "graphics-document",
    "graphics-object",
    "graphics-symbol",
    "grid",
    "gridcell",
    "group",
    "heading",
    "img",
    "insertion",
    "link",
    "list",
    "listbox",
    "listitem",
    "log",
    "main",
    "marquee",
    "math",
    "menu",
    "menubar",
    "menuitem",
    "menuitemcheckbox",
    "menuitemradio",
    "meter",
    "navigation",
    "note",
    "option",
    "paragraph",
    "progressbar",
    "radio",
    "radiogroup",
    "region",
    "row",
    "rowgroup",
    "rowheader",
    "scrollbar",
    "search",
    "searchbox",
    "separator",
    "slider",
    "spinbutton",
    "status",
    "strong",
    "subscript",
    "superscript",
    "switch",
    "tab",
    "table",
    "tablist",
    "tabpanel",
    "term",
    "textbox",
    "time",
    "timer",
    "toolbar",
    "tooltip",
    "tree",
    "treegrid",
    "treeitem",
});

static_assert(kRoleTokens.size() == static_cast<std::size_t>(AccessibilityRole::StaticText));
static_assert(std::ranges::is_sorted(kRoleTokens));

}  // namespace

std::string_view ToString(AccessibilityRole role) {
  if (role == AccessibilityRole::StaticText) {
    return "StaticText";
  }
  const auto index = static_cast<std::size_t>(role);
  UTILS_RELEASE_ASSERT(index < kRoleTokens.size());
  return kRoleTokens[index];
}

std::optional<AccessibilityRole> ParseAccessibilityRole(std::string_view token) {
  const auto it = std::ranges::lower_bound(kRoleTokens, token);
  if (it == kRoleTokens.end() || *it != token) {
    return std::nullopt;
  }
  return static_cast<AccessibilityRole>(it - kRoleTokens.begin());
}

std::ostream& operator<<(std::ostream& os, AccessibilityRole role) {
  return os << ToString(role);
}

}  // namespace donner::svg
