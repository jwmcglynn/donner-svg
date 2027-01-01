#pragma once
/**
 * @file Display.h
 *
 * Defines the \ref donner::svg::Display enum, which is used to determine how an element is
 * rendered.
 */

#include <cstdint>
#include <ostream>

#include "donner/base/Utils.h"

namespace donner::svg {

/**
 * The parsed result of the CSS 'display' property, see
 * https://www.w3.org/TR/css-display-3/#the-display-properties. A value that can be written in
 * several ways, such as "flex" and "block flex", is one enumerator.
 *
 * Note that in SVG2, 'none' hides an element and other values render it as normal, see
 * https://www.w3.org/TR/SVG2/render.html#VisibilityControl
 *
 * > Elements that have any other display value than none are rendered as normal.
 *
 * The exception is 'contents', which CSS Display 3 defines for SVG elements, see
 * https://www.w3.org/TR/css-display-3/#unbox-svg
 */
enum class Display : uint8_t {
  Inline,       ///< [DEFAULT] "inline": Causes an element to generate one or more inline boxes.
  Block,        ///< "block": Causes an element to generate a block box.
  ListItem,     ///< "list-item": Causes an element to act as a list item.
  InlineBlock,  ///< "inline-block": Causes an element to generate an inline-level block container.
  Table,        ///< "table": Specifies that an element defines a block-level table, see
                ///< https://www.w3.org/TR/CSS2/tables.html#table-display.
  InlineTable,  ///< "inline-table": Specifies that an element defines a inline-level table, see
                ///< https://www.w3.org/TR/CSS2/tables.html#table-display.
  TableRowGroup,     ///< "table-row-group": Specifies that an element groups one or more rows.
  TableHeaderGroup,  ///< "table-header-group": Like 'table-row-group', but for visual formatting,
                     ///< the row group is always displayed before all other rows and row groups and
                     ///< after any top captions.
  TableFooterGroup,  ///< "table-footer-group": Like 'table-row-group', but for visual formatting,
                     ///< the row group is always displayed after all other rows and row groups and
                     ///< before any bottom captions.
  TableRow,          ///< "table-row": Specifies that an element is a row of cells.
  TableColumnGroup,  ///< "table-column-group": Specifies that an element groups one or more
                     ///< columns.
  TableColumn,       ///< "table-column": Specifies that an element is a column of cells.
  TableCell,         ///< "table-cell": Specifies that an element represents a table cell.
  TableCaption,      ///< "table-caption": Specifies a caption for the table.
  None,              ///< "none": The element is not rendered.
  Contents,          ///< "contents": The element has no box, and its content is shown in its place.
  FlowRoot,          ///< "flow-root": A block box with a formatting context of its own.
  Flex,              ///< "flex": A block-level flex container.
  InlineFlex,        ///< "inline-flex": An inline-level flex container.
  Grid,              ///< "grid": A block-level grid container.
  InlineGrid,        ///< "inline-grid": An inline-level grid container.
  Ruby,              ///< "ruby": An inline-level ruby container.
  BlockRuby,         ///< "block ruby": A block box that holds a ruby container.
  RubyBase,          ///< "ruby-base": A ruby base.
  RubyText,          ///< "ruby-text": A ruby annotation.
  RubyBaseContainer,  ///< "ruby-base-container": A container of ruby bases.
  RubyTextContainer,  ///< "ruby-text-container": A container of ruby annotations.
  FlowRootListItem,   ///< "flow-root list-item": A list item with a formatting context of its own.
  InlineListItem,     ///< "inline list-item": An inline-level list item.
  InlineFlowRootListItem,  ///< "inline flow-root list-item": An inline-level list item with a
                           ///< formatting context of its own.
  RunIn,                   ///< "run-in": A run-in box, which can become part of the block after it.
  RunInFlowRoot,  ///< "run-in flow-root": A run-in box with a formatting context of its own.
  RunInTable,     ///< "run-in table": A run-in table.
  RunInFlex,      ///< "run-in flex": A run-in flex container.
  RunInGrid,      ///< "run-in grid": A run-in grid container.
  RunInRuby,      ///< "run-in ruby": A run-in ruby container.
  RunInListItem,  ///< "run-in list-item": A run-in list item.
  RunInFlowRootListItem,  ///< "run-in flow-root list-item": A run-in list item with a formatting
                          ///< context of its own.
  WebkitBox,        ///< "-webkit-box": A block-level flex container of the 2009 flexbox draft.
  WebkitInlineBox,  ///< "-webkit-inline-box": An inline-level flex container of the 2009 flexbox
                    ///< draft.
};

/**
 * Ostream output operator for \ref Display enum, outputs the CSS value.
 */
inline std::ostream& operator<<(std::ostream& os, Display value) {
  switch (value) {
    case Display::Inline: return os << "inline";
    case Display::Block: return os << "block";
    case Display::ListItem: return os << "list-item";
    case Display::InlineBlock: return os << "inline-block";
    case Display::Table: return os << "table";
    case Display::InlineTable: return os << "inline-table";
    case Display::TableRowGroup: return os << "table-row-group";
    case Display::TableHeaderGroup: return os << "table-header-group";
    case Display::TableFooterGroup: return os << "table-footer-group";
    case Display::TableRow: return os << "table-row";
    case Display::TableColumnGroup: return os << "table-column-group";
    case Display::TableColumn: return os << "table-column";
    case Display::TableCell: return os << "table-cell";
    case Display::TableCaption: return os << "table-caption";
    case Display::None: return os << "none";
    case Display::Contents: return os << "contents";
    case Display::FlowRoot: return os << "flow-root";
    case Display::Flex: return os << "flex";
    case Display::InlineFlex: return os << "inline-flex";
    case Display::Grid: return os << "grid";
    case Display::InlineGrid: return os << "inline-grid";
    case Display::Ruby: return os << "ruby";
    case Display::BlockRuby: return os << "block ruby";
    case Display::RubyBase: return os << "ruby-base";
    case Display::RubyText: return os << "ruby-text";
    case Display::RubyBaseContainer: return os << "ruby-base-container";
    case Display::RubyTextContainer: return os << "ruby-text-container";
    case Display::FlowRootListItem: return os << "flow-root list-item";
    case Display::InlineListItem: return os << "inline list-item";
    case Display::InlineFlowRootListItem: return os << "inline flow-root list-item";
    case Display::RunIn: return os << "run-in";
    case Display::RunInFlowRoot: return os << "run-in flow-root";
    case Display::RunInTable: return os << "run-in table";
    case Display::RunInFlex: return os << "run-in flex";
    case Display::RunInGrid: return os << "run-in grid";
    case Display::RunInRuby: return os << "run-in ruby";
    case Display::RunInListItem: return os << "run-in list-item";
    case Display::RunInFlowRootListItem: return os << "run-in flow-root list-item";
    case Display::WebkitBox: return os << "-webkit-box";
    case Display::WebkitInlineBox: return os << "-webkit-inline-box";
  }

  UTILS_UNREACHABLE();  // LCOV_EXCL_LINE
}

}  // namespace donner::svg
