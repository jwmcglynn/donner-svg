#include "donner/svg/components/accessibility/AriaTraits.h"

#include <algorithm>
#include <array>

#include "donner/base/Utils.h"

namespace donner::svg::components {

namespace {

using Aria = AriaAttribute;
using Role = AccessibilityRole;

/// Name of each attribute, in the order of \ref AriaAttribute.
constexpr auto kAttributeNames = std::to_array<std::string_view>({
    "aria-activedescendant",
    "aria-atomic",
    "aria-autocomplete",
    "aria-busy",
    "aria-checked",
    "aria-colcount",
    "aria-colindex",
    "aria-colspan",
    "aria-controls",
    "aria-current",
    "aria-describedby",
    "aria-description",
    "aria-details",
    "aria-disabled",
    "aria-dropeffect",
    "aria-errormessage",
    "aria-expanded",
    "aria-flowto",
    "aria-grabbed",
    "aria-haspopup",
    "aria-hidden",
    "aria-invalid",
    "aria-keyshortcuts",
    "aria-label",
    "aria-labelledby",
    "aria-level",
    "aria-live",
    "aria-modal",
    "aria-multiline",
    "aria-multiselectable",
    "aria-orientation",
    "aria-owns",
    "aria-placeholder",
    "aria-posinset",
    "aria-pressed",
    "aria-readonly",
    "aria-relevant",
    "aria-required",
    "aria-roledescription",
    "aria-rowcount",
    "aria-rowindex",
    "aria-rowspan",
    "aria-selected",
    "aria-setsize",
    "aria-sort",
    "aria-valuemax",
    "aria-valuemin",
    "aria-valuenow",
    "aria-valuetext",
});

static_assert(kAttributeNames.size() == static_cast<std::size_t>(Aria::Valuetext) + 1);
static_assert(std::ranges::is_sorted(kAttributeNames));

/// Characteristics of each role, in the order of \ref AccessibilityRole.
constexpr auto kRoleTraits = std::to_array<RoleTraits>({
    {Role::Alert, NameFrom::Author, false, {}},
    {Role::Alertdialog, NameFrom::Author, false, {Aria::Modal}},
    {Role::Application, NameFrom::Author, false, {Aria::Activedescendant, Aria::Expanded}},
    {Role::Article, NameFrom::Author, false, {Aria::Posinset, Aria::Setsize}},
    {Role::Banner, NameFrom::Author, false, {}},
    {Role::Blockquote, NameFrom::Author, false, {}},
    {Role::Button, NameFrom::Contents, true, {Aria::Expanded, Aria::Pressed}},
    {Role::Caption, NameFrom::Prohibited, false, {}},
    {Role::Cell,
     NameFrom::Contents,
     false,
     {Aria::Colindex, Aria::Colspan, Aria::Rowindex, Aria::Rowspan}},
    {Role::Checkbox,
     NameFrom::Contents,
     true,
     {Aria::Checked, Aria::Expanded, Aria::Readonly, Aria::Required}},
    {Role::Code, NameFrom::Prohibited, false, {}},
    {Role::Columnheader,
     NameFrom::Contents,
     false,
     {Aria::Colindex, Aria::Colspan, Aria::Expanded, Aria::Readonly, Aria::Required, Aria::Rowindex,
      Aria::Rowspan, Aria::Selected, Aria::Sort}},
    {Role::Combobox,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Autocomplete, Aria::Expanded, Aria::Readonly, Aria::Required}},
    {Role::Complementary, NameFrom::Author, false, {}},
    {Role::Contentinfo, NameFrom::Author, false, {}},
    {Role::Definition, NameFrom::Author, false, {}},
    {Role::Deletion, NameFrom::Prohibited, false, {}},
    {Role::Dialog, NameFrom::Author, false, {Aria::Modal}},
    {Role::Directory, NameFrom::Author, false, {}},
    {Role::Document, NameFrom::Author, false, {}},
    {Role::Emphasis, NameFrom::Prohibited, false, {}},
    {Role::Feed, NameFrom::Author, false, {}},
    {Role::Figure, NameFrom::Author, false, {}},
    {Role::Form, NameFrom::Author, false, {}},
    {Role::Generic, NameFrom::Prohibited, false, {}},
    {Role::GraphicsDocument, NameFrom::Author, false, {Aria::Expanded}},
    {Role::GraphicsObject, NameFrom::Contents, false, {Aria::Activedescendant, Aria::Expanded}},
    {Role::GraphicsSymbol, NameFrom::Author, true, {Aria::Expanded}},
    {Role::Grid,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Colcount, Aria::Multiselectable, Aria::Readonly,
      Aria::Rowcount}},
    {Role::Gridcell,
     NameFrom::Contents,
     false,
     {Aria::Colindex, Aria::Colspan, Aria::Expanded, Aria::Readonly, Aria::Required, Aria::Rowindex,
      Aria::Rowspan, Aria::Selected}},
    {Role::Group, NameFrom::Author, false, {Aria::Activedescendant}},
    {Role::Heading, NameFrom::Contents, false, {Aria::Level}},
    {Role::Img, NameFrom::Author, true, {}},
    {Role::Insertion, NameFrom::Prohibited, false, {}},
    {Role::Link, NameFrom::Contents, false, {Aria::Expanded}},
    {Role::List, NameFrom::Author, false, {}},
    {Role::Listbox,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Expanded, Aria::Multiselectable, Aria::Orientation,
      Aria::Readonly, Aria::Required}},
    {Role::Listitem, NameFrom::Author, false, {Aria::Level, Aria::Posinset, Aria::Setsize}},
    {Role::Log, NameFrom::Author, false, {}},
    {Role::Main, NameFrom::Author, false, {}},
    {Role::Marquee, NameFrom::Author, false, {}},
    {Role::Math, NameFrom::Author, false, {}},
    {Role::Menu, NameFrom::Author, false, {Aria::Activedescendant, Aria::Orientation}},
    {Role::Menubar, NameFrom::Author, false, {Aria::Activedescendant, Aria::Orientation}},
    {Role::Menuitem, NameFrom::Contents, false, {Aria::Expanded, Aria::Posinset, Aria::Setsize}},
    {Role::Menuitemcheckbox,
     NameFrom::Contents,
     true,
     {Aria::Checked, Aria::Expanded, Aria::Posinset, Aria::Setsize}},
    {Role::Menuitemradio,
     NameFrom::Contents,
     true,
     {Aria::Checked, Aria::Expanded, Aria::Posinset, Aria::Setsize}},
    {Role::Meter,
     NameFrom::Author,
     true,
     {Aria::Valuemax, Aria::Valuemin, Aria::Valuenow, Aria::Valuetext}},
    {Role::Navigation, NameFrom::Author, false, {}},
    {Role::Note, NameFrom::Author, false, {}},
    {Role::Option,
     NameFrom::Contents,
     true,
     {Aria::Checked, Aria::Posinset, Aria::Selected, Aria::Setsize}},
    {Role::Paragraph, NameFrom::Prohibited, false, {}},
    {Role::Progressbar,
     NameFrom::Author,
     true,
     {Aria::Valuemax, Aria::Valuemin, Aria::Valuenow, Aria::Valuetext}},
    {Role::Radio, NameFrom::Contents, true, {Aria::Checked, Aria::Posinset, Aria::Setsize}},
    {Role::Radiogroup,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Orientation, Aria::Readonly, Aria::Required}},
    {Role::Region, NameFrom::Author, false, {}},
    {Role::Row,
     NameFrom::Contents,
     false,
     {Aria::Activedescendant, Aria::Colindex, Aria::Expanded, Aria::Level, Aria::Posinset,
      Aria::Rowindex, Aria::Selected, Aria::Setsize}},
    {Role::Rowgroup, NameFrom::Author, false, {}},
    {Role::Rowheader,
     NameFrom::Contents,
     false,
     {Aria::Colindex, Aria::Colspan, Aria::Expanded, Aria::Readonly, Aria::Required, Aria::Rowindex,
      Aria::Rowspan, Aria::Selected, Aria::Sort}},
    {Role::Scrollbar,
     NameFrom::Author,
     true,
     {Aria::Orientation, Aria::Valuemax, Aria::Valuemin, Aria::Valuenow, Aria::Valuetext}},
    {Role::Search, NameFrom::Author, false, {}},
    {Role::Searchbox,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Autocomplete, Aria::Multiline, Aria::Placeholder,
      Aria::Readonly, Aria::Required}},
    {Role::Separator,
     NameFrom::Author,
     true,
     {Aria::Orientation, Aria::Valuemax, Aria::Valuemin, Aria::Valuenow, Aria::Valuetext}},
    {Role::Slider,
     NameFrom::Author,
     true,
     {Aria::Orientation, Aria::Readonly, Aria::Valuemax, Aria::Valuemin, Aria::Valuenow,
      Aria::Valuetext}},
    {Role::Spinbutton,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Readonly, Aria::Required, Aria::Valuemax, Aria::Valuemin,
      Aria::Valuenow, Aria::Valuetext}},
    {Role::Status, NameFrom::Author, false, {}},
    {Role::Strong, NameFrom::Prohibited, false, {}},
    {Role::Subscript, NameFrom::Prohibited, false, {}},
    {Role::Superscript, NameFrom::Prohibited, false, {}},
    {Role::Switch,
     NameFrom::Contents,
     true,
     {Aria::Checked, Aria::Expanded, Aria::Readonly, Aria::Required}},
    {Role::Tab,
     NameFrom::Contents,
     true,
     {Aria::Expanded, Aria::Posinset, Aria::Selected, Aria::Setsize}},
    {Role::Table, NameFrom::Author, false, {Aria::Colcount, Aria::Rowcount}},
    {Role::Tablist,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Multiselectable, Aria::Orientation}},
    {Role::Tabpanel, NameFrom::Author, false, {}},
    {Role::Term, NameFrom::Author, false, {}},
    {Role::Textbox,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Autocomplete, Aria::Multiline, Aria::Placeholder,
      Aria::Readonly, Aria::Required}},
    {Role::Time, NameFrom::Author, false, {}},
    {Role::Timer, NameFrom::Author, false, {}},
    {Role::Toolbar, NameFrom::Author, false, {Aria::Activedescendant, Aria::Orientation}},
    {Role::Tooltip, NameFrom::Contents, false, {}},
    {Role::Tree,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Multiselectable, Aria::Orientation, Aria::Required}},
    {Role::Treegrid,
     NameFrom::Author,
     false,
     {Aria::Activedescendant, Aria::Colcount, Aria::Multiselectable, Aria::Orientation,
      Aria::Readonly, Aria::Required, Aria::Rowcount}},
    {Role::Treeitem,
     NameFrom::Contents,
     false,
     {Aria::Checked, Aria::Expanded, Aria::Level, Aria::Posinset, Aria::Selected, Aria::Setsize}},
});

static_assert(kRoleTraits.size() == static_cast<std::size_t>(Role::StaticText));
static_assert([] {
  for (std::size_t i = 0; i < kRoleTraits.size(); ++i) {
    if (static_cast<std::size_t>(kRoleTraits[i].role) != i) {
      return false;
    }
  }
  return true;
}());

}  // namespace

const RoleTraits& TraitsOf(AccessibilityRole role) {
  const auto index = static_cast<std::size_t>(role);
  UTILS_RELEASE_ASSERT(index < kRoleTraits.size());
  return kRoleTraits[index];
}

std::string_view NameOf(AriaAttribute attribute) {
  return kAttributeNames[static_cast<std::size_t>(attribute)];
}

std::optional<AriaAttribute> ParseAriaAttribute(std::string_view name) {
  const auto it = std::ranges::lower_bound(kAttributeNames, name);
  if (it == kAttributeNames.end() || *it != name) {
    return std::nullopt;
  }
  return static_cast<AriaAttribute>(it - kAttributeNames.begin());
}

}  // namespace donner::svg::components
