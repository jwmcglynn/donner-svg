#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <ostream>
#include <string_view>

namespace donner::svg {

/**
 * Role of an \ref AccessibilityNode: the non-abstract roles of WAI-ARIA 1.2 and of the WAI-ARIA
 * Graphics Module, each named after its token, plus \ref AccessibilityRole::StaticText.
 *
 * The `none` and `presentation` roles have no value, because they remove an element from the
 * accessibility tree.
 *
 * @see https://www.w3.org/TR/wai-aria-1.2/#role_definitions
 * @see https://www.w3.org/TR/graphics-aria-1.0/#role_definitions
 */
enum class AccessibilityRole : std::uint8_t {
  Alert,             //!< `alert`
  Alertdialog,       //!< `alertdialog`
  Application,       //!< `application`
  Article,           //!< `article`
  Banner,            //!< `banner`
  Blockquote,        //!< `blockquote`
  Button,            //!< `button`
  Caption,           //!< `caption`
  Cell,              //!< `cell`
  Checkbox,          //!< `checkbox`
  Code,              //!< `code`
  Columnheader,      //!< `columnheader`
  Combobox,          //!< `combobox`
  Complementary,     //!< `complementary`
  Contentinfo,       //!< `contentinfo`
  Definition,        //!< `definition`
  Deletion,          //!< `deletion`
  Dialog,            //!< `dialog`
  Directory,         //!< `directory`
  Document,          //!< `document`
  Emphasis,          //!< `emphasis`
  Feed,              //!< `feed`
  Figure,            //!< `figure`
  Form,              //!< `form`
  Generic,           //!< `generic`
  GraphicsDocument,  //!< `graphics-document`
  GraphicsObject,    //!< `graphics-object`
  GraphicsSymbol,    //!< `graphics-symbol`
  Grid,              //!< `grid`
  Gridcell,          //!< `gridcell`
  Group,             //!< `group`
  Heading,           //!< `heading`
  Img,               //!< `img`
  Insertion,         //!< `insertion`
  Link,              //!< `link`
  List,              //!< `list`
  Listbox,           //!< `listbox`
  Listitem,          //!< `listitem`
  Log,               //!< `log`
  Main,              //!< `main`
  Marquee,           //!< `marquee`
  Math,              //!< `math`
  Menu,              //!< `menu`
  Menubar,           //!< `menubar`
  Menuitem,          //!< `menuitem`
  Menuitemcheckbox,  //!< `menuitemcheckbox`
  Menuitemradio,     //!< `menuitemradio`
  Meter,             //!< `meter`
  Navigation,        //!< `navigation`
  Note,              //!< `note`
  Option,            //!< `option`
  Paragraph,         //!< `paragraph`
  Progressbar,       //!< `progressbar`
  Radio,             //!< `radio`
  Radiogroup,        //!< `radiogroup`
  Region,            //!< `region`
  Row,               //!< `row`
  Rowgroup,          //!< `rowgroup`
  Rowheader,         //!< `rowheader`
  Scrollbar,         //!< `scrollbar`
  Search,            //!< `search`
  Searchbox,         //!< `searchbox`
  Separator,         //!< `separator`
  Slider,            //!< `slider`
  Spinbutton,        //!< `spinbutton`
  Status,            //!< `status`
  Strong,            //!< `strong`
  Subscript,         //!< `subscript`
  Superscript,       //!< `superscript`
  Switch,            //!< `switch`
  Tab,               //!< `tab`
  Table,             //!< `table`
  Tablist,           //!< `tablist`
  Tabpanel,          //!< `tabpanel`
  Term,              //!< `term`
  Textbox,           //!< `textbox`
  Time,              //!< `time`
  Timer,             //!< `timer`
  Toolbar,           //!< `toolbar`
  Tooltip,           //!< `tooltip`
  Tree,              //!< `tree`
  Treegrid,          //!< `treegrid`
  Treeitem,          //!< `treeitem`
  StaticText,        //!< Text that no other node provides. Not a WAI-ARIA role.
};

/**
 * Get the token of a role, such as "graphics-document", or "StaticText".
 *
 * @param role Role to name.
 */
std::string_view ToString(AccessibilityRole role);

/**
 * Get the role that a single token of a `role` attribute names. The comparison is case-sensitive,
 * as for other SVG attribute values.
 *
 * @param token Token without whitespace.
 * @return The role, or \c std::nullopt for `none`, `presentation`, abstract and unknown roles.
 */
std::optional<AccessibilityRole> ParseAccessibilityRole(std::string_view token);

/**
 * Ostream output operator for \ref AccessibilityRole, outputs its token.
 *
 * @param os Output stream.
 * @param role Role to output.
 */
std::ostream& operator<<(std::ostream& os, AccessibilityRole role);

}  // namespace donner::svg
