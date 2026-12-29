/**
 * Tests for \ref donner::svg::Display enum and its ostream output operator.
 */

#include "donner/svg/core/Display.h"

#include <gtest/gtest.h>

#include "donner/base/tests/BaseTestUtils.h"

namespace donner::svg {

/// @test Ostream output \c operator<< for all \ref Display values.
TEST(DisplayTest, OstreamOutput) {
  EXPECT_THAT(Display::Inline, ToStringIs("inline"));
  EXPECT_THAT(Display::Block, ToStringIs("block"));
  EXPECT_THAT(Display::ListItem, ToStringIs("list-item"));
  EXPECT_THAT(Display::InlineBlock, ToStringIs("inline-block"));
  EXPECT_THAT(Display::Table, ToStringIs("table"));
  EXPECT_THAT(Display::InlineTable, ToStringIs("inline-table"));
  EXPECT_THAT(Display::TableRowGroup, ToStringIs("table-row-group"));
  EXPECT_THAT(Display::TableHeaderGroup, ToStringIs("table-header-group"));
  EXPECT_THAT(Display::TableFooterGroup, ToStringIs("table-footer-group"));
  EXPECT_THAT(Display::TableRow, ToStringIs("table-row"));
  EXPECT_THAT(Display::TableColumnGroup, ToStringIs("table-column-group"));
  EXPECT_THAT(Display::TableColumn, ToStringIs("table-column"));
  EXPECT_THAT(Display::TableCell, ToStringIs("table-cell"));
  EXPECT_THAT(Display::TableCaption, ToStringIs("table-caption"));
  EXPECT_THAT(Display::None, ToStringIs("none"));
  EXPECT_THAT(Display::Contents, ToStringIs("contents"));
  EXPECT_THAT(Display::FlowRoot, ToStringIs("flow-root"));
  EXPECT_THAT(Display::Flex, ToStringIs("flex"));
  EXPECT_THAT(Display::InlineFlex, ToStringIs("inline-flex"));
  EXPECT_THAT(Display::Grid, ToStringIs("grid"));
  EXPECT_THAT(Display::InlineGrid, ToStringIs("inline-grid"));
  EXPECT_THAT(Display::Ruby, ToStringIs("ruby"));
  EXPECT_THAT(Display::BlockRuby, ToStringIs("block ruby"));
  EXPECT_THAT(Display::RubyBase, ToStringIs("ruby-base"));
  EXPECT_THAT(Display::RubyText, ToStringIs("ruby-text"));
  EXPECT_THAT(Display::RubyBaseContainer, ToStringIs("ruby-base-container"));
  EXPECT_THAT(Display::RubyTextContainer, ToStringIs("ruby-text-container"));
  EXPECT_THAT(Display::FlowRootListItem, ToStringIs("flow-root list-item"));
  EXPECT_THAT(Display::InlineListItem, ToStringIs("inline list-item"));
  EXPECT_THAT(Display::InlineFlowRootListItem, ToStringIs("inline flow-root list-item"));
  EXPECT_THAT(Display::RunIn, ToStringIs("run-in"));
  EXPECT_THAT(Display::RunInFlowRoot, ToStringIs("run-in flow-root"));
  EXPECT_THAT(Display::RunInTable, ToStringIs("run-in table"));
  EXPECT_THAT(Display::RunInFlex, ToStringIs("run-in flex"));
  EXPECT_THAT(Display::RunInGrid, ToStringIs("run-in grid"));
  EXPECT_THAT(Display::RunInRuby, ToStringIs("run-in ruby"));
  EXPECT_THAT(Display::RunInListItem, ToStringIs("run-in list-item"));
  EXPECT_THAT(Display::RunInFlowRootListItem, ToStringIs("run-in flow-root list-item"));
  EXPECT_THAT(Display::WebkitBox, ToStringIs("-webkit-box"));
  EXPECT_THAT(Display::WebkitInlineBox, ToStringIs("-webkit-inline-box"));
}

}  // namespace donner::svg
