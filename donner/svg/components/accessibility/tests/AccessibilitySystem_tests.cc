/// @file
/// Tests of the accessibility tree through \ref donner::svg::ComputeAccessibilityTree. Expected
/// trees have one line for each node; see \ref donner::svg::AccessibilityTree for the format.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/svg/SVGAccessibilityQuery.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGTitleElement.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/accessibility/AriaTraits.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::Le;
using testing::Optional;
using testing::SizeIs;

namespace donner::svg {

namespace {

/// Prints a tree without bounds, after a line break so that a raw string can start on its own line.
std::string Print(AccessibilityTree tree) {
  for (AccessibilityNode& node : tree.nodes) {
    node.worldBounds.reset();
  }
  std::ostringstream out;
  out << "\n" << tree;
  return out.str();
}

/// Computes and prints the tree of a document with \p content inside its outermost `svg`.
std::string TreeOf(std::string_view content) {
  return Print(ComputeAccessibilityTree(instantiateSubtree(content)));
}

/// Same as \ref TreeOf, for a user who prefers \p languages.
std::string TreeForLanguages(std::vector<RcString> languages, std::string_view content) {
  SVGDocument document = instantiateSubtree(content);
  document.setUserLanguages(std::move(languages));
  return Print(ComputeAccessibilityTree(document));
}

/// Get the tokens of all roles whose characteristics match \p predicate, in alphabetical order.
template <typename Predicate>
std::vector<std::string_view> RolesWhere(const Predicate& predicate) {
  std::vector<std::string_view> result;
  for (int i = 0; i < static_cast<int>(AccessibilityRole::StaticText); ++i) {
    const auto role = static_cast<AccessibilityRole>(i);
    if (predicate(components::TraitsOf(role))) {
      result.push_back(ToString(role));
    }
  }
  return result;
}

/// Get the names of all nodes with \p role in a document with \p content, in document order.
std::vector<std::string> NamesOf(AccessibilityRole role, std::string_view content) {
  std::vector<std::string> result;
  for (const AccessibilityNode& node :
       ComputeAccessibilityTree(instantiateSubtree(content)).nodes) {
    if (node.role == role) {
      result.push_back(node.name);
    }
  }
  return result;
}

std::size_t TotalTextSize(const AccessibilityTree& tree) {
  std::size_t size = 0;
  for (const AccessibilityNode& node : tree.nodes) {
    size += node.name.size() + node.description.size();
  }
  return size;
}

/// Content for a `text`: \p count `tspan` elements with 500 empty ones in each. They are in groups
/// because the parser drops the text of an element with more than 4,096 direct children.
std::string GroupsOfEmptySpans(std::size_t count) {
  std::string group = "<tspan>";
  for (std::size_t i = 0; i < 500; ++i) {
    group += "<tspan/>";
  }
  group += "</tspan>";
  std::string content;
  for (std::size_t i = 0; i < count; ++i) {
    content += group;
  }
  return content;
}

constexpr std::string_view kOnlyRoot = R"(
graphics-document ""
)";

}  // namespace

// Which elements are included. https://www.w3.org/TR/svg-aam-1.0/#include_elements

TEST(AccessibilitySystemTests, ElementsWithoutSemanticsAreOmitted) {
  EXPECT_THAT(TreeOf(R"(
      <g><rect width="5" height="5"/></g>
      <use href="#c"/>
      <circle id="c" r="5"/>
      <image width="5" height="5"/>
      <a><rect width="5" height="5"/></a>)"),
              Eq(kOnlyRoot));
}

TEST(AccessibilitySystemTests, AuthoredSemanticsIncludeAnElement) {
  EXPECT_THAT(TreeOf(R"(
      <rect id="title" width="5" height="5"><title>T</title></rect>
      <rect id="desc" width="5" height="5"><desc>D</desc></rect>
      <rect id="label" width="5" height="5" aria-label="L"/>
      <rect id="roledescription" width="5" height="5" aria-roledescription="bar"/>
      <rect id="labelledby" width="5" height="5" aria-labelledby="title"/>
      <rect id="describedby" width="5" height="5" aria-describedby="title"/>
      <rect id="global" width="5" height="5" aria-live="polite"/>
      <rect id="tabindex" width="5" height="5" tabindex="-1"/>
      <rect id="role" width="5" height="5" role="note"/>)"),
              Eq(R"(
graphics-document ""
  graphics-symbol "T" #title
  graphics-symbol "" #desc description="D"
  graphics-symbol "L" #label
  graphics-symbol "" #roledescription aria-roledescription="bar"
  graphics-symbol "T" #labelledby aria-labelledby="title"->1
  graphics-symbol "" #describedby description="T" aria-describedby="title"->1
  graphics-symbol "" #global aria-live="polite"
  graphics-symbol "" #tabindex focusable
  note "" #role
)"));
}

TEST(AccessibilitySystemTests, BlankAndInvalidSemanticsDoNotIncludeAnElement) {
  EXPECT_THAT(TreeOf(R"(
      <rect width="5" height="5"><title> </title><desc/></rect>
      <rect width="5" height="5" aria-label=" "/>
      <rect width="5" height="5" aria-roledescription=""/>
      <rect width="5" height="5" aria-labelledby="missing"/>
      <rect width="5" height="5" aria-describedby="missing"/>
      <rect width="5" height="5" tabindex="first"/>
      <rect width="5" height="5" role="bar"/>
      <rect width="5" height="5" aria-checked="true"/>
      <rect width="5" height="5" aria-unknown="true"/>
      <g><g><title>Not a direct child of the outer group</title></g></g>)"),
              Eq(R"(
graphics-document ""
  group "Not a direct child of the outer group"
)"));
}

// https://www.w3.org/TR/wai-aria-1.2/#tree_inclusion
TEST(AccessibilitySystemTests, ReferenceFromAnotherElementIncludesAnElement) {
  EXPECT_THAT(TreeOf(R"(
      <rect id="a" width="5" height="5"/>
      <rect id="b" width="5" height="5"/>
      <rect id="c" width="5" height="5"/>
      <rect id="d" width="5" height="5"/>
      <rect id="hidden" width="5" height="5" visibility="hidden"/>
      <g role="button" aria-label="Open" aria-controls="a missing" aria-details="b"/>
      <g role="textbox" aria-label="Name" aria-errormessage="c"/>
      <g role="listbox" aria-label="List" aria-activedescendant="d"/>
      <g role="note" aria-label="Note" aria-details="hidden"/>)"),
              Eq(R"(
graphics-document ""
  graphics-symbol "" #a
  graphics-symbol "" #b
  graphics-symbol "" #c
  graphics-symbol "" #d
  button "Open" aria-controls="a missing"->1 aria-details="b"->2
  textbox "Name" aria-errormessage="c"->3
  listbox "List" aria-activedescendant="d"->4
  note "Note" aria-details="hidden"
)"));
}

// https://html.spec.whatwg.org/multipage/common-microsyntaxes.html#rules-for-parsing-integers
TEST(AccessibilitySystemTests, TabIndexIsParsedAsInHtml) {
  EXPECT_THAT(TreeOf(R"(
      <g id="space" tabindex=" 1"/>
      <g id="plus" tabindex="+2"/>
      <g id="suffix" tabindex="3px"/>
      <g id="large" tabindex="99999999999999999999"/>
      <g id="empty" tabindex=""/>
      <g id="sign" tabindex="-"/>
      <g id="fraction" tabindex=".5"/>
      <g visibility="hidden">
        <g id="zero" tabindex="-0"/>
        <g id="negative" tabindex="-1"/>
      </g>)"),
              Eq(R"(
graphics-document ""
  group "" #space focusable
  group "" #plus focusable
  group "" #suffix focusable
  group "" #large focusable
  group "" #zero focusable
)"));
}

// Which elements are excluded. https://www.w3.org/TR/svg-aam-1.0/#exclude_elements

TEST(AccessibilitySystemTests, ElementsThatAreNotRenderedAreExcluded) {
  EXPECT_THAT(TreeOf(R"(
      <defs role="group" aria-label="x"><g aria-label="x" tabindex="0"/></defs>
      <symbol role="group" aria-label="x"><text>x</text></symbol>
      <clipPath aria-label="x"><rect width="5" height="5" aria-label="x"/></clipPath>
      <linearGradient aria-label="x" role="img"/>
      <g display="none" aria-label="x"><text>x</text></g>
      <g style="display: none" aria-hidden="false" tabindex="0" aria-label="x"/>
      <g systemLanguage="tlh" aria-label="x"/>
      <text>shown<tspan display="none" aria-label="x">x</tspan></text>
      <tspan aria-label="x">x</tspan>
      <unknown aria-label="x" role="img"/>)"),
              Eq(R"(
graphics-document ""
  group "shown"
)"));
}

TEST(AccessibilitySystemTests, PaintAndClippingContentIsExcluded) {
  EXPECT_THAT(TreeOf(R"svg(
      <pattern id="p" width="5" height="5" patternUnits="userSpaceOnUse">
        <rect width="5" height="5"><title>x</title></rect>
        <text aria-label="x">x</text>
      </pattern>
      <mask id="m"><rect width="9" height="9" fill="white"><title>x</title></rect></mask>
      <clipPath id="c"><rect width="9" height="9" aria-label="x" tabindex="0"/></clipPath>
      <marker id="k" markerWidth="2" markerHeight="2">
        <rect width="2" height="2" aria-label="x"/>
        <a href="#x"><title>x</title><rect width="1" height="1"/></a>
      </marker>
      <rect width="9" height="9" fill="url(#p)" aria-label="pattern fill"/>
      <rect width="9" height="9" stroke="url(#p)" aria-label="pattern stroke"/>
      <rect width="9" height="9" mask="url(#m)" aria-label="mask"/>
      <rect width="9" height="9" clip-path="url(#c)" aria-label="clip path"/>
      <path d="M 0 0 L 5 5 L 9 0" marker-start="url(#k)" marker-mid="url(#k)"
          marker-end="url(#k)" aria-label="markers"/>)svg"),
              Eq(R"(
graphics-document ""
  graphics-symbol "pattern fill"
  graphics-symbol "pattern stroke"
  graphics-symbol "mask"
  graphics-symbol "clip path"
  graphics-symbol "markers"
)"));
}

TEST(AccessibilitySystemTests, SwitchIsTransparentAndExposesTheSelectedChild) {
  EXPECT_THAT(TreeOf(R"(
      <switch role="group" aria-label="x" tabindex="0">
        <g systemLanguage="tlh"><title>Klingon</title></g>
        <g systemLanguage="en"><title>English</title></g>
        <g><title>Other</title></g>
      </switch>)"),
              Eq(R"(
graphics-document ""
  group "English"
)"));
}

TEST(AccessibilitySystemTests, InvisibleElementsAreExcludedUnlessInteractive) {
  EXPECT_THAT(TreeOf(R"(
      <g visibility="hidden">
        <rect aria-label="auto" width="5" height="5"/>
        <rect aria-label="visible" width="5" height="5" pointer-events="visible"/>
        <rect aria-label="none" width="5" height="5" pointer-events="none"/>
        <rect aria-label="all" width="5" height="5" pointer-events="all"/>
        <rect aria-label="fill" width="5" height="5" pointer-events="fill"/>
        <rect aria-label="stroke" width="5" height="5" pointer-events="stroke"/>
        <rect aria-label="box" width="5" height="5" pointer-events="bounding-box"/>
        <rect aria-label="painted" width="5" height="5" pointer-events="painted"/>
        <rect aria-label="unpainted" width="5" height="5" pointer-events="painted" fill="none"/>
        <rect aria-label="override" width="5" height="5" aria-hidden="false"/>
        <rect aria-label="focus" width="5" height="5" tabindex="0"/>
        <rect aria-label="script focus" width="5" height="5" tabindex="-1"/>
      </g>
      <rect aria-label="collapse" width="5" height="5" visibility="collapse"/>)"),
              Eq(R"(
graphics-document ""
  graphics-symbol "all"
  graphics-symbol "fill"
  graphics-symbol "stroke"
  graphics-symbol "box"
  graphics-symbol "painted"
  graphics-symbol "override"
  graphics-symbol "focus" focusable
)"));
}

TEST(AccessibilitySystemTests, InvisibleContainersAreExcludedUnlessTheContentIsVisible) {
  EXPECT_THAT(TreeOf(R"svg(
      <defs>
        <rect id="visible" width="5" height="5" visibility="visible"/>
        <rect id="inherits" width="5" height="5"/>
        <marker id="m" markerWidth="2" markerHeight="2"><rect width="2" height="2"/></marker>
      </defs>
      <g visibility="hidden">
        <g aria-label="hidden"><rect width="5" height="5"/></g>
        <g aria-label="shown"><rect width="5" height="5" visibility="visible"/></g>
        <use aria-label="hidden use" href="#inherits"/>
        <use aria-label="shown use" href="#visible"/>
        <text aria-label="hidden text">x</text>
        <text aria-label="shown text">x<tspan visibility="visible">y</tspan></text>
        <path aria-label="no marker" d="M 0 0 L 5 5"/>
        <path aria-label="marker" d="M 0 0 L 5 5" marker-end="url(#m)"/>
      </g>)svg"),
              Eq(R"(
graphics-document ""
  group "shown"
  graphics-object "shown use"
  group "shown text" description="y"
    StaticText "y"
  graphics-symbol "marker"
)"));
}

TEST(AccessibilitySystemTests, AriaHiddenExcludesTheSubtreeExceptFocusableContent) {
  EXPECT_THAT(TreeOf(R"(
      <g aria-hidden="true" aria-label="x">
        <text>x</text>
        <g aria-hidden="false" aria-label="x"/>
        <a href="#top"><title>Top</title></a>
        <a href="#top" tabindex="-1"><title>x</title></a>
        <rect role="none" tabindex="0" width="5" height="5"/>
      </g>
      <g aria-hidden="TRUE" aria-label="not a true value"/>)"),
              Eq(R"(
graphics-document ""
  link "Top" focusable
  graphics-symbol "" focusable
  group "not a true value"
)"));
}

TEST(AccessibilitySystemTests, HiddenRootLeavesFocusableContentAtTheTopLevel) {
  SVGDocument document = instantiateSubtree(R"(
      <text>x</text>
      <a href="#a"><title>A</title></a>
      <a href="#b"><title>B</title></a>)");
  document.svgElement().setAttribute("aria-hidden", "true");
  EXPECT_THAT(Print(ComputeAccessibilityTree(document)), Eq(R"(
link "A" focusable
link "B" focusable
)"));

  document.svgElement().setAttribute("display", "none");
  EXPECT_THAT(ComputeAccessibilityTree(document), Eq(AccessibilityTree()));
}

// Roles. https://www.w3.org/TR/svg-aam-1.0/#mapping_role_table

TEST(AccessibilitySystemTests, DefaultRoles) {
  EXPECT_THAT(TreeOf(R"(
      <path id="p" d="M 0 0 L 5 5" aria-label="path"/>
      <circle r="5" aria-label="circle"/>
      <ellipse rx="5" ry="5" aria-label="ellipse"/>
      <line x2="5" y2="5" aria-label="line"/>
      <polygon points="0,0 5,5 5,0" aria-label="polygon"/>
      <polyline points="0,0 5,5 5,0" aria-label="polyline"/>
      <rect width="5" height="5" aria-label="rect"/>
      <g aria-label="g"/>
      <image width="5" height="5" aria-label="image"/>
      <svg width="5" height="5"/>
      <use href="#p" aria-label="use"/>
      <a aria-label="a without href"/>
      <a href="#p" aria-label="a"/>
      <a xlink:href="#p" aria-label="a with xlink:href"/>
      <foreignObject width="5" height="5" aria-label="foreignObject"/>
      <text>text <tspan aria-label="tspan">x</tspan>
        <textPath href="#p" aria-label="textPath">y</textPath></text>)"),
              Eq(R"(
graphics-document ""
  graphics-symbol "path" #p
  graphics-symbol "circle"
  graphics-symbol "ellipse"
  graphics-symbol "line"
  graphics-symbol "polygon"
  graphics-symbol "polyline"
  graphics-symbol "rect"
  group "g"
  img "image"
  graphics-document ""
  graphics-object "use"
    graphics-symbol "path" #p
  group "a without href"
  link "a" focusable
  link "a with xlink:href" focusable
  group "foreignObject"
  group "text tspan textPath"
    group "tspan" description="x"
      StaticText "x"
    group "textPath" description="y"
      StaticText "y"
)"));
}

// https://www.w3.org/TR/wai-aria-1.2/#host_general_role
TEST(AccessibilitySystemTests, RoleIsTheFirstKnownToken) {
  EXPECT_THAT(TreeOf(R"(
      <g role="button" aria-label="one token"/>
      <g role=" chart&#9;button img " aria-label="fallback"/>
      <g role="widget button" aria-label="abstract"/>
      <g role="Button img" aria-label="case-sensitive"/>
      <g role="button, img" aria-label="comma"/>
      <g role="graphics-object group" aria-label="graphics module"/>
      <g role="chart" aria-label="unknown"/>
      <text role="chart">unknown</text>
      <g role="" aria-label="empty"/>)"),
              Eq(R"(
graphics-document ""
  button "one token"
  button "fallback"
  button "abstract"
  img "case-sensitive"
  img "comma"
  graphics-object "graphics module"
  group "unknown"
  group "unknown"
  group "empty"
)"));
}

// https://www.w3.org/TR/core-aam-1.2/#role-map-region-nameless
TEST(AccessibilitySystemTests, FormAndRegionNeedAName) {
  EXPECT_THAT(TreeOf(R"(
      <g role="region" aria-label="Map"/>
      <g role="form"><title>Search</title></g>
      <g role="region"/>
      <g role="region" aria-live="polite"/>
      <g role="region list"/>
      <g role="form region list" aria-label="Both"/>
      <text role="region">Text is not a name</text>
      <text role="region none">Presentational</text>)"),
              Eq(R"(
graphics-document ""
  region "Map"
  form "Search"
  group "" aria-live="polite"
  list ""
  form "Both"
  group "Text is not a name"
  StaticText "Presentational"
)"));
}

TEST(AccessibilitySystemTests, PresentationalRolesRemoveOnlyTheElement) {
  EXPECT_THAT(TreeOf(R"(
      <g role="none"><title>x</title><rect width="5" height="5" aria-label="content"/></g>
      <g role="presentation"><title>x</title></g>
      <text role="none">text <tspan>and</tspan> more</text>
      <g role="chart none"><title>x</title></g>
      <g role="group none"><title>first token</title></g>)"),
              Eq(R"(
graphics-document ""
  graphics-symbol "content"
  StaticText "text"
  StaticText "and"
  StaticText "more"
  group "first token"
)"));
}

// https://www.w3.org/TR/wai-aria-1.3/#conflict_resolution_presentation_none
TEST(AccessibilitySystemTests, FocusAndGlobalAttributesOverridePresentationalRoles) {
  EXPECT_THAT(TreeOf(R"(
      <g role="none" tabindex="0"/>
      <g role="none" tabindex="-1"/>
      <a role="none" href="#x"/>
      <g role="none" aria-describedby="missing"/>
      <g role="none" aria-label="label"/>
      <g role="none" aria-level="2"/>
      <g role="none" aria-live=""/>)"),
              Eq(R"(
graphics-document ""
  group "" focusable
  group "" focusable
  link "" focusable
  group "" aria-describedby="missing"
  group "label"
)"));
}

// https://www.w3.org/TR/wai-aria-1.2/#childrenArePresentational
TEST(AccessibilitySystemTests, ContentOfSomeRolesIsPresentational) {
  EXPECT_THAT(TreeOf(R"(
      <g role="img" aria-label="Chart">
        <rect width="5" height="5"><title>x</title></rect>
        <g role="list"/>
        <text>x</text>
        <a href="#more"><title>More</title><text>x</text></a>
        <rect width="5" height="5" aria-label="global attribute"/>
      </g>
      <g role="button"><text>Save <tspan>all</tspan></text></g>)"),
              Eq(R"(
graphics-document ""
  img "Chart"
    link "More" focusable
    graphics-symbol "global attribute"
  button "Save all"
)"));
}

// States and properties. https://www.w3.org/TR/wai-aria-1.2/#states_and_properties

TEST(AccessibilitySystemTests, RolesDetermineTheSupportedAttributes) {
  EXPECT_THAT(TreeOf(R"(
      <g role="checkbox" aria-label="box" aria-level="2" aria-checked="mixed" aria-busy="true"/>
      <g role="heading" aria-label="heading" aria-level="2" aria-checked="true"/>
      <g role="switch" aria-label="inherits" aria-checked="true" aria-readonly="true"/>
      <g role="slider" aria-label="slider" aria-valuenow="as authored" aria-valuemin=""/>
      <g role="separator" aria-valuenow="1" aria-orientation="vertical"/>
      <g role="separator" aria-valuenow="1" tabindex="0"/>
      <g role="generic" aria-label="x" aria-roledescription="x" aria-labelledby="x" id="x"/>)"),
              Eq(R"(
graphics-document ""
  checkbox "box" aria-busy="true" aria-checked="mixed"
  heading "heading" aria-level="2"
  switch "inherits" aria-checked="true" aria-readonly="true"
  slider "slider" aria-valuenow="as authored"
  separator "" aria-orientation="vertical"
  separator "" focusable aria-valuenow="1"
  generic "" #x
)"));
}

TEST(AccessibilitySystemTests, EveryAttributeIsSupportedByARole) {
  EXPECT_THAT(TreeOf(R"(
      <g role="note" id="n" aria-atomic="true" aria-busy="true" aria-current="page"
          aria-details="n" aria-disabled="true" aria-dropeffect="copy" aria-errormessage="n"/>
      <g role="button" aria-expanded="false" aria-flowto="n" aria-grabbed="false"
          aria-haspopup="menu" aria-invalid="true" aria-pressed="mixed"/>
      <g role="treegrid" aria-colcount="3" aria-keyshortcuts="A" aria-multiselectable="true"
          aria-relevant="text" aria-rowcount="4"/>
      <g role="columnheader" aria-colindex="1" aria-colspan="2" aria-rowindex="1" aria-rowspan="1"
          aria-selected="false" aria-sort="none"/>
      <g role="textbox" aria-autocomplete="list" aria-multiline="true" aria-placeholder="Name"
          aria-required="true"/>
      <g role="dialog" aria-modal="true"/>
      <g role="listitem" aria-posinset="1" aria-setsize="2"/>
      <g role="slider" aria-valuemax="9" aria-valuemin="1" aria-valuetext="low"/>)"),
              Eq(R"(
graphics-document ""
  note "" #n aria-atomic="true" aria-busy="true" aria-current="page" aria-details="n"->1 aria-disabled="true" aria-dropeffect="copy" aria-errormessage="n"->1
  button "" aria-expanded="false" aria-flowto="n"->1 aria-grabbed="false" aria-haspopup="menu" aria-invalid="true" aria-pressed="mixed"
  treegrid "" aria-colcount="3" aria-keyshortcuts="A" aria-multiselectable="true" aria-relevant="text" aria-rowcount="4"
  columnheader "" aria-colindex="1" aria-colspan="2" aria-rowindex="1" aria-rowspan="1" aria-selected="false" aria-sort="none"
  textbox "" aria-autocomplete="list" aria-multiline="true" aria-placeholder="Name" aria-required="true"
  dialog "" aria-modal="true"
  listitem "" aria-posinset="1" aria-setsize="2"
  slider "" aria-valuemax="9" aria-valuemin="1" aria-valuetext="low"
)"));
}

TEST(AccessibilitySystemTests, RelationsReferToNodes) {
  EXPECT_THAT(TreeOf(R"(
      <g id="list" role="listbox" aria-label="List" tabindex="0" aria-activedescendant="two"
          aria-owns="three one three hidden">
        <g id="one" role="option"><text>1</text></g>
        <g id="two" role="option"><text>2</text></g>
      </g>
      <g id="three" role="option"><text>3</text></g>
      <g id="hidden" display="none"/>)"),
              Eq(R"(
graphics-document ""
  listbox "List" #list focusable aria-activedescendant="two"->3 aria-owns="three one three hidden"->4->2->4
    option "1" #one
    option "2" #two
  option "3" #three
)"));
}

// Names. https://www.w3.org/TR/svg-aam-1.0/#mapping_additional_nd

TEST(AccessibilitySystemTests, NamePrecedence) {
  EXPECT_THAT(TreeOf(R"(
      <text id="other">by ID</text>
      <a href="#x" aria-labelledby="other" aria-label="label" xlink:title="link title">
        <title>title</title><text>content</text></a>
      <a href="#x" aria-label="label" xlink:title="link title">
        <title>title</title><text role="none">content</text></a>
      <a href="#x" xlink:title="link title"><title>title</title></a>
      <a href="#x" xlink:title="link title"><rect width="5" height="5"/></a>
      <a href="#x"><g><text role="none">content</text></g></a>
      <g xlink:title="not a link" aria-live="off"/>)"),
              Eq(R"(
graphics-document ""
  group "by ID" #other
  link "by ID" description="title" focusable aria-labelledby="other"->1
    group "content"
  link "label" description="title" focusable
    StaticText "content"
  link "title" description="link title" focusable
  link "link title" focusable
  link "content" focusable
  group "" aria-live="off"
)"));
}

TEST(AccessibilitySystemTests, NameFromContentDependsOnTheRole) {
  EXPECT_THAT(TreeOf(R"(
      <g role="button"><text>Yes</text><text>No</text></g>
      <g role="heading">
        <circle r="5"><title>Icon</title></circle>
        <text>Title</text>
        <text display="none">x</text>
        <text aria-hidden="true">x</text>
        <defs><text>x</text></defs>
      </g>
      <g role="list"><text>Item</text></g>
      <text role="note">Remark</text>
      <text role="paragraph" aria-label="x">Paragraph</text>)"),
              Eq(R"(
graphics-document ""
  button "Yes No"
  heading "Icon Title"
    graphics-symbol "Icon"
    group "Title"
  list ""
    group "Item"
  note "" description="Remark"
    StaticText "Remark"
  paragraph "" description="Paragraph"
    StaticText "Paragraph"
)"));
}

// https://www.w3.org/TR/accname-1.2/#comp_labelledby
TEST(AccessibilitySystemTests, LabelledbyReferences) {
  EXPECT_THAT(TreeOf(R"(
      <text id="file">Report.pdf</text>
      <g id="joined" aria-labelledby="  file&#10;missing joined-2 file "/>
      <g id="joined-2" aria-label=" two
          words "/>
      <g id="itself" aria-label="Delete" aria-labelledby="itself file"/>
      <g id="missing-only" aria-labelledby="missing"><title>fallback</title></g>
      <g id="nameless" role="img"/>
      <g id="empty" aria-labelledby="nameless" aria-label="fallback"/>)"),
              Eq(R"(
graphics-document ""
  group "Report.pdf" #file
  group "Report.pdf two words" #joined aria-labelledby="  file
missing joined-2 file "->1->3->1
  group "two words" #joined-2
  group "Delete Report.pdf" #itself aria-labelledby="itself file"->4->1
  group "fallback" #missing-only aria-labelledby="missing"
  img "" #nameless
  group "fallback" #empty aria-labelledby="nameless"->6
)"));
}

TEST(AccessibilitySystemTests, LabelledbyCyclesEnd) {
  EXPECT_THAT(TreeOf(R"(
      <g id="a" aria-labelledby="b"><title>A</title></g>
      <g id="b" aria-labelledby="c"><title>B</title></g>
      <g id="c" aria-labelledby="a"/>
      <g id="self" aria-labelledby="self"/>
      <text id="t">outer <tspan aria-labelledby="t">inner</tspan></text>)"),
              Eq(R"(
graphics-document ""
  group "B" #a description="A" aria-labelledby="b"->2
  group "B" #b aria-labelledby="c"->3
  group "A" #c aria-labelledby="a"->1
  group "" #self aria-labelledby="self"->4
  group "outer inner" #t
    group "outer inner" description="inner" aria-labelledby="t"->5
      StaticText "inner"
)"));
}

// https://www.w3.org/TR/accname-1.2/#comp_hidden_not_referenced
TEST(AccessibilitySystemTests, ReferencesReadHiddenElements) {
  EXPECT_THAT(TreeOf(R"(
      <g id="hidden" display="none"><text>all<tspan visibility="hidden"> of it</tspan></text></g>
      <text id="shown">only<tspan visibility="hidden"> x</tspan><tspan> this</tspan></text>
      <defs><text id="defs">definition</text></defs>
      <g id="aria-hidden" aria-hidden="true"><g aria-label="too"/></g>
      <g aria-labelledby="hidden"/>
      <g aria-labelledby="shown"/>
      <g aria-labelledby="defs"/>
      <g aria-labelledby="aria-hidden"/>)"),
              Eq(R"(
graphics-document ""
  group "only this" #shown
  group "all of it" aria-labelledby="hidden"
  group "only this" aria-labelledby="shown"->1
  group "definition" aria-labelledby="defs"
  group "too" aria-labelledby="aria-hidden"
)"));
}

TEST(AccessibilitySystemTests, ReferencesToDescriptiveElements) {
  EXPECT_THAT(TreeOf(R"(
      <g aria-labelledby="t d"><title id="t">Title</title><desc id="d">Description</desc></g>
      <g aria-labelledby="m" aria-describedby="t2"><title id="t2">Tooltip</title></g>
      <metadata id="m">Meta <b>data</b></metadata>)"),
              Eq(R"(
graphics-document ""
  group "Title Description" description="Description" aria-labelledby="t d"
  group "Meta data" description="Tooltip" aria-describedby="t2" aria-labelledby="m"
)"));
}

// https://www.w3.org/TR/accname-1.2/#comp_embedded_control
TEST(AccessibilitySystemTests, RangeValuesInContent) {
  EXPECT_THAT(TreeOf(R"(
      <g role="checkbox">
        <text>Flash</text>
        <g role="slider" aria-label="x" aria-valuenow="5"/>
        <g role="meter" aria-valuenow="5" aria-valuetext="often"/>
        <text>times</text>
      </g>)"),
              Eq(R"(
graphics-document ""
  checkbox "Flash 5 often times"
    slider "x" aria-valuenow="5"
)"));
}

// https://www.w3.org/TR/accname-1.2/#comp_embedded_control, where the control is in the label of
// "another widget". So a range never names itself with its own value.
TEST(AccessibilitySystemTests, RangeValuesThroughReferences) {
  EXPECT_THAT(TreeOf(R"(
      <g id="now" role="slider" aria-valuenow="5"/>
      <g role="button" aria-labelledby="now"/>
      <g role="button" aria-label="Mute" aria-describedby="now"/>
      <g id="text" role="slider" aria-label="Volume" aria-valuenow="5" aria-valuetext="low"/>
      <g role="button" aria-labelledby="text"/>
      <g id="unset" role="slider" aria-label="Volume"/>
      <g role="button" aria-labelledby="unset"/>
      <g id="itself" role="slider" aria-label="Volume" aria-valuenow="5" aria-labelledby="itself"/>
      <g id="panel">
        <g role="slider" aria-label="Volume" aria-valuenow="5" aria-labelledby="panel"/>
      </g>)"),
              Eq(R"(
graphics-document ""
  slider "" #now aria-valuenow="5"
  button "5" aria-labelledby="now"->1
  button "Mute" description="5" aria-describedby="now"->1
  slider "Volume" #text aria-valuenow="5" aria-valuetext="low"
  button "low" aria-labelledby="text"->4
  slider "Volume" #unset
  button "Volume" aria-labelledby="unset"->6
  slider "Volume" #itself aria-labelledby="itself"->8 aria-valuenow="5"
  group "" #panel
    slider "Volume" aria-labelledby="panel"->9 aria-valuenow="5"
)"));
}

// https://www.w3.org/TR/accname-1.2/#comp_embedded_control_textbox
TEST(AccessibilitySystemTests, TextBoxValuesInNames) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="box" role="textbox" aria-label="Times"><text>5</text></g>
      <g role="button" aria-labelledby="box"/>
      <g id="search" role="searchbox" aria-label="Search"><text>star</text></g>
      <g role="button" aria-labelledby="search"/>
      <g id="empty" role="textbox" aria-label="Notes"/>
      <g role="button" aria-labelledby="empty"/>
      <text role="button">Flash
        <tspan role="textbox" aria-label="number of times">3</tspan> times</text>)"),
              ElementsAre("5", "star", "Notes", "Flash 3 times"));
  EXPECT_THAT(NamesOf(AccessibilityRole::Textbox, R"(
      <g id="itself" role="textbox" aria-label="Times" aria-labelledby="itself">
        <text>5</text>
      </g>)"),
              ElementsAre("Times"));
}

// https://www.w3.org/TR/accname-1.2/#comp_embedded_control_combobox_or_listbox
TEST(AccessibilitySystemTests, ChosenOptionsOfListBoxesInNames) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="size" role="listbox" aria-label="Size">
        <g role="option"><text>Small</text></g>
        <g role="option" aria-selected="true"><text>Large</text></g>
      </g>
      <g role="button" aria-labelledby="size"/>
      <g id="colors" role="listbox" aria-multiselectable="true">
        <g role="group" aria-label="Warm">
          <g role="option" aria-selected="true" aria-label="Red"/>
          <g role="option" aria-selected="false" aria-label="Orange"/>
        </g>
        <g role="option" aria-selected="true"><title>Blue</title></g>
      </g>
      <g role="button" aria-labelledby="colors"/>
      <g id="owner" role="listbox" aria-label="Owner" aria-owns="owned"/>
      <g id="owned" role="option" aria-selected="true" aria-label="Owned"/>
      <g role="button" aria-labelledby="owner"/>
      <g role="button">
        <text>Show</text>
        <g role="listbox" aria-label="Count">
          <g role="option" aria-selected="true"><text>3</text></g>
          <g role="option"><text>4</text></g>
        </g>
        <text>rows</text>
      </g>)"),
              ElementsAre("Large", "Red Blue", "Owned", "Show 3 rows"));
}

// The active option has the focus, which the query does not know, but it is not selected.
TEST(AccessibilitySystemTests, ListBoxesWithoutAChosenOptionInNames) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="labelled" role="listbox" aria-label="Shape" aria-activedescendant="active">
        <g id="active" role="option" aria-label="Star"/>
        <g role="option" aria-label="Circle" aria-selected="false"/>
      </g>
      <g role="button" aria-labelledby="labelled"/>
      <g id="unlabelled" role="listbox"><g role="option" aria-label="Star"/></g>
      <g role="button" aria-labelledby="unlabelled" aria-label="Fallback"/>
      <g id="hidden-option" role="listbox" aria-label="Fruit">
        <g role="option" aria-selected="true" aria-label="Pear" display="none"/>
      </g>
      <g role="button" aria-labelledby="hidden-option"/>
      <g id="hidden-list" role="listbox" aria-label="Fruit" display="none">
        <g role="option" aria-selected="true" aria-label="Pear"/>
      </g>
      <g role="button" aria-labelledby="hidden-list"/>)"),
              ElementsAre("Shape", "Fallback", "Fruit", "Pear"));
}

// https://www.w3.org/TR/wai-aria-1.2/#combobox: without a chosen option, the value is the content.
TEST(AccessibilitySystemTests, ComboBoxValuesInNames) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="content" role="combobox" aria-label="Times"><text>3</text></g>
      <g role="button" aria-labelledby="content"/>
      <g id="inside" role="combobox" aria-label="Times">
        <g role="textbox"/>
        <g role="listbox">
          <g role="option" aria-selected="true"><text>1</text></g>
          <g role="option"><text>2</text></g>
        </g>
      </g>
      <g role="button" aria-labelledby="inside"/>
      <g id="units" role="listbox" aria-label="Units">
        <g role="option" aria-selected="true" aria-label="cm"/>
      </g>
      <g id="controls" role="combobox" aria-label="Unit" aria-controls="units"/>
      <g role="button" aria-labelledby="controls"/>
      <g id="owns" role="combobox" aria-label="Unit" aria-owns="units"/>
      <g role="button" aria-labelledby="owns"/>
      <g id="typed" role="combobox" aria-label="Unit" aria-controls="units"><text>mm</text></g>
      <g role="button" aria-labelledby="typed"/>
      <g id="empty" role="combobox" aria-label="Font"/>
      <g role="button" aria-labelledby="empty"/>
      <g id="hidden-units" role="listbox" display="none">
        <g role="option" aria-selected="true" aria-label="in"/>
      </g>
      <g id="collapsed" role="combobox" aria-label="Length" aria-controls="hidden-units"/>
      <g role="button" aria-labelledby="collapsed"/>)"),
              ElementsAre("3", "1", "cm", "cm", "mm", "Font", "Length"));
}

// https://www.w3.org/TR/wai-aria-1.2/#combobox lists the roles of popups.
TEST(AccessibilitySystemTests, ComboBoxPopupsAreNotItsValue) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="list" role="combobox" aria-label="Size">
        <g role="listbox" aria-label="Choices"><g role="option" aria-label="S"/></g>
      </g>
      <g role="button" aria-labelledby="list"/>
      <g id="tree" role="combobox" aria-label="Folder">
        <g role="tree"><g role="treeitem" aria-selected="true" aria-label="Home"/></g>
      </g>
      <g role="button" aria-labelledby="tree"/>
      <g id="grid" role="combobox" aria-label="Date">
        <g role="grid"><g role="row"><g role="gridcell"><text>27</text></g></g></g>
      </g>
      <g role="button" aria-labelledby="grid"/>
      <g id="dialog" role="combobox" aria-label="Color">
        <g><g role="dialog" aria-label="Picker"/></g>
      </g>
      <g role="button" aria-labelledby="dialog"/>
      <g id="typed" role="combobox" aria-label="Times">
        <text>3</text>
        <g role="group"><g role="listbox" aria-label="Choices"/></g>
      </g>
      <g role="button" aria-labelledby="typed"/>
      <g id="unlabelled" role="combobox"><g role="listbox" aria-label="Choices"/></g>
      <g role="button" aria-labelledby="unlabelled" aria-label="Fallback"/>
      <g id="chosen" role="combobox" aria-label="Times">
        <text>1</text>
        <g role="dialog">
          <g role="listbox"><g role="option" aria-selected="true" aria-label="10"/></g>
        </g>
      </g>
      <g role="button" aria-labelledby="chosen"/>)"),
              ElementsAre("Size", "Folder", "Date", "Color", "3", "Fallback", "10"));
}

TEST(AccessibilitySystemTests, ChosenOptionsContributeOnce) {
  EXPECT_THAT(NamesOf(AccessibilityRole::Button, R"(
      <g id="size" role="listbox" aria-label="Size">
        <g id="large" role="option" aria-selected="true" aria-label="Large"/>
      </g>
      <g role="button" aria-labelledby="large size"/>
      <g role="button">
        <g id="list" role="listbox" aria-label="List">
          <g role="option" aria-selected="true" aria-labelledby="list" aria-label="Option"/>
        </g>
      </g>
      <g id="outer" role="listbox" aria-label="Outer" aria-owns="cycle"/>
      <g id="cycle" role="option" aria-selected="true">
        <text>Cycle</text>
        <g role="listbox" aria-label="Inner" aria-owns="cycle"/>
      </g>
      <g role="button" aria-labelledby="outer"/>)"),
              ElementsAre("Large", "Option", "Cycle"));
}

// https://www.w3.org/TR/SVG2/struct.html#DescriptionAndTitleElements
TEST(AccessibilitySystemTests, TitleAndDescInTheLanguageOfTheUser) {
  constexpr std::string_view kStar = R"(
      <g lang="en"><g>
        <title>Favourite</title>
        <title lang="en-us">Favorite</title>
        <title lang="de" xml:lang="nl">Favoriet</title>
        <title lang="">*</title>
        <desc lang="nl">Ster</desc>
        <desc>Star</desc>
      </g></g>)";
  const auto expected = [](std::string_view name, std::string_view description) {
    return "\ngraphics-document \"\"\n  group \"" + std::string(name) + "\" description=\"" +
           std::string(description) + "\"\n";
  };
  EXPECT_THAT(TreeForLanguages({"en-US"}, kStar), Eq(expected("Favorite", "Star")));
  EXPECT_THAT(TreeForLanguages({"en"}, kStar), Eq(expected("Favourite", "Star")));
  EXPECT_THAT(TreeForLanguages({"en-AU"}, kStar), Eq(expected("Favourite", "Star")));
  EXPECT_THAT(TreeForLanguages({"NL", "en"}, kStar), Eq(expected("Favoriet", "Ster")));
  EXPECT_THAT(TreeForLanguages({"nl-BE"}, kStar), Eq(expected("Favoriet", "Ster")));
  EXPECT_THAT(TreeForLanguages({"fr", "nl"}, kStar), Eq(expected("Favoriet", "Ster")));
  EXPECT_THAT(TreeForLanguages({"fr"}, kStar), Eq(expected("*", "Ster")));
}

TEST(AccessibilitySystemTests, TitleSelectionSkipsBlankTitles) {
  EXPECT_THAT(TreeOf(R"(
      <g><title/><title>First</title><title>Second</title></g>
      <g><title lang="fr">Un</title><title lang="de">Eins</title></g>
      <g><title>  With <b>markup</b><!-- x --> <![CDATA[& data]]>  </title></g>)"),
              Eq(R"(
graphics-document ""
  group "First"
  group "Un"
  group "With markup & data"
)"));
}

// Descriptions. https://www.w3.org/TR/svg-aam-1.0/#mapping_additional_nd

TEST(AccessibilitySystemTests, DescriptionPrecedence) {
  EXPECT_THAT(TreeOf(R"(
      <text id="other">by ID</text>
      <text aria-label="1" aria-describedby="missing other" aria-description="attribute"
        ><desc>desc</desc><title>title</title>content</text>
      <text aria-label="2" aria-description="attribute"
        ><desc>desc</desc><title>title</title>content</text>
      <text aria-label="3"><desc>desc</desc><title>title</title>content</text>
      <text aria-label="4"><title>title</title>content</text>
      <g aria-label="5"><title>title</title></g>
      <g><title>6</title></g>
      <text>7</text>
      <g aria-describedby="missing"><title>8</title><desc>desc</desc></g>)"),
              Eq(R"(
graphics-document ""
  group "by ID" #other
  group "1" description="by ID" aria-describedby="missing other"->1
    StaticText "content"
  group "2" description="attribute"
    StaticText "content"
  group "3" description="desc"
    StaticText "content"
  group "4" description="content"
    StaticText "content"
  group "5" description="title"
  group "6"
  group "7"
  group "8" description="desc" aria-describedby="missing"
)"));
}

// Text content

TEST(AccessibilitySystemTests, TextContentIsOneName) {
  EXPECT_THAT(TreeOf(R"(
      <path id="p" d="M 0 0 L 50 0"/>
      <text>
        Two  <tspan>w<tspan>or</tspan></tspan>ds
        <![CDATA[<raw>]]>
      </text>
      <text><textPath href="#p">On a path</textPath></text>
      <text>x<textPath href="#missing">no path</textPath></text>)"),
              Eq(R"(
graphics-document ""
  group "Two words <raw>"
  group "On a path"
  group "x"
)"));
}

// https://www.w3.org/TR/SVG2/text.html#TextPathElementHrefAttribute
TEST(AccessibilitySystemTests, TextOnAMissingPathIsExcluded) {
  EXPECT_THAT(TreeOf(R"(
      <g id="group"/>
      <text>a<textPath href="#missing" aria-label="path">b<tspan role="link">c</tspan></textPath></text>
      <text>d<textPath href="#group"><tspan aria-label="part">e</tspan></textPath></text>)"),
              Eq(R"(
graphics-document ""
  group "a"
  group "d"
)"));
}

TEST(AccessibilitySystemTests, PartsOfTextWithSemanticsHaveNodes) {
  EXPECT_THAT(TreeOf(R"(
      <text>See <a href="#docs">the docs</a>, <tspan aria-label="or">/</tspan> ask</text>
      <text aria-label="Label">a<tspan role="link">b</tspan>c</text>)"),
              Eq(R"(
graphics-document ""
  group "See the docs, or ask"
    link "the docs" focusable
    group "or" description="/"
      StaticText "/"
  group "Label" description="abc"
    StaticText "a"
    link "b"
    StaticText "c"
)"));
}

// Reused content. https://www.w3.org/TR/svg-aam-1.0/#mapping_use_shadow_tree

TEST(AccessibilitySystemTests, UseExposesItsInstance) {
  EXPECT_THAT(TreeOf(R"(
      <defs>
        <g id="star"><title>Star</title><text>5 <tspan>points</tspan></text></g>
        <symbol id="sun"><title>Sun</title><circle r="5" aria-label="disk"/></symbol>
        <g id="sky"><use href="#sun"><title>Nested</title></use></g>
      </defs>
      <use href="#star"/>
      <use id="favorite" href="#star"><title>Favorite</title></use>
      <use href="#sun"/>
      <use href="#sky"/>
      <use href="#missing" aria-label="broken"/>)"),
              Eq(R"(
graphics-document ""
  group "Star" #star
    group "5 points"
  graphics-object "Favorite" #favorite
    group "Star" #star
      group "5 points"
  graphics-object "Sun" #sun
    graphics-symbol "disk"
  graphics-object "Nested"
    graphics-object "Sun" #sun
      graphics-symbol "disk"
  graphics-object "broken"
)"));
}

TEST(AccessibilitySystemTests, ReferencesInAnInstancePreferTheSameInstance) {
  EXPECT_THAT(TreeOf(R"(
      <defs>
        <g id="field">
          <text id="label">Inner</text>
          <g role="button" aria-labelledby="label suffix" aria-controls="label"/>
        </g>
      </defs>
      <text id="suffix">Outer</text>
      <use href="#field"/>
      <g id="light" aria-labelledby="label" aria-controls="label"/>)"),
              Eq(R"(
graphics-document ""
  group "Outer" #suffix
  group "Inner" #label
  button "Inner Outer" aria-controls="label"->2 aria-labelledby="label suffix"->2->1
  group "Inner" #light aria-controls="label" aria-labelledby="label"
)"));
}

// Bounds

TEST(AccessibilitySystemTests, BoundsAreInDocumentCoordinates) {
  SVGDocument document = instantiateSubtree(R"svg(
      <defs><rect id="r" width="2" height="2"/></defs>
      <g transform="translate(10 20)" aria-label="group">
        <rect x="1" y="2" width="3" height="4" stroke="black" stroke-width="10" aria-label="rect"/>
        <g><circle cx="10" cy="10" r="5" aria-hidden="true"/></g>
      </g>
      <use href="#r" x="50" y="60" aria-label="use"/>
      <g aria-label="empty"/>)svg",
                                            {}, Vector2i(100, 100));
  const AccessibilityTree tree = ComputeAccessibilityTree(document);
  ASSERT_THAT(tree.nodes, SizeIs(5)) << tree;
  EXPECT_THAT(tree.nodes[0].worldBounds, Optional(BoxEq(Vector2d(11, 22), Vector2d(52, 62))));
  EXPECT_THAT(tree.nodes[1].worldBounds, Optional(BoxEq(Vector2d(11, 22), Vector2d(25, 35))));
  EXPECT_THAT(tree.nodes[2].worldBounds, Optional(BoxEq(Vector2d(11, 22), Vector2d(14, 26))));
  EXPECT_THAT(tree.nodes[3].worldBounds, Optional(BoxEq(Vector2d(50, 60), Vector2d(52, 62))));
  EXPECT_THAT(tree.nodes[4].worldBounds, Eq(std::nullopt));

  const auto rect = document.querySelector("g > rect")->cast<SVGRectElement>();
  EXPECT_THAT(tree.nodes[2].worldBounds, Eq(rect.worldBounds()));
}

TEST(AccessibilitySystemTests, TextBounds) {
  const AccessibilityTree tree =
      ComputeAccessibilityTree(instantiateSubtree(R"(
      <defs><text id="t">Reused <tspan aria-label="part">text</tspan></text></defs>
      <text x="10" y="50" role="none">Plain <tspan aria-label="part">text</tspan></text>
      <use href="#t"/>)",
                                                  {}, Vector2i(200, 100)));
  ASSERT_THAT(tree.nodes, SizeIs(7)) << tree;
  const AccessibilityNode& plain = tree.nodes[1];
  const AccessibilityNode& part = tree.nodes[2];
  const AccessibilityNode& reused = tree.nodes[4];
  const AccessibilityNode& reusedPart = tree.nodes[5];
  EXPECT_THAT(plain.name, Eq("Plain"));
  EXPECT_THAT(reused.name, Eq("Reused part"));
  EXPECT_THAT(reusedPart.worldBounds, Eq(std::nullopt));
  if (!IsTextBuiltIn()) {
    EXPECT_THAT(plain.worldBounds, Eq(std::nullopt));
    EXPECT_THAT(part.worldBounds, Eq(std::nullopt));
    EXPECT_THAT(reused.worldBounds, Eq(std::nullopt));
    return;
  }

  ASSERT_TRUE(plain.worldBounds && part.worldBounds && reused.worldBounds) << tree;
  EXPECT_THAT(plain.worldBounds->topLeft.x, testing::DoubleNear(10.0, 0.01));
  EXPECT_THAT(part.worldBounds->topLeft.x, testing::Gt(plain.worldBounds->topLeft.x));
  EXPECT_THAT(part.worldBounds->bottomRight.x,
              testing::DoubleNear(plain.worldBounds->bottomRight.x, 0.01));
  EXPECT_THAT(reused.worldBounds->topLeft.x, testing::DoubleNear(0.0, 0.01));
}

// The text engine has no glyph cells for vertical text. That is not a limit.
TEST(AccessibilitySystemTests, VerticalTextHasNoBounds) {
  const AccessibilityTree tree =
      ComputeAccessibilityTree(instantiateSubtree(R"(
      <text id="t" x="50" y="10" writing-mode="vertical-rl">a<tspan aria-label="part">b</tspan></text>
      <g aria-label="group"><rect width="5" height="6"/><use href="#t"/></g>)",
                                                  {}, Vector2i(100, 100)));
  EXPECT_TRUE(tree.complete);
  std::vector<std::string> measured;
  for (const AccessibilityNode& node : tree.nodes) {
    if (node.worldBounds) {
      measured.push_back(node.name);
    }
  }
  EXPECT_THAT(measured, testing::ElementsAre("", "group")) << tree;
  EXPECT_THAT(tree.nodes[0].worldBounds, Optional(BoxEq(Vector2d(0, 0), Vector2d(5, 6))));
}

TEST(AccessibilitySystemTests, ManyReusedLabelsHaveBounds) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::size_t kInstances = 500;
  std::string content = R"(<defs><text id="t">A label with some words</text></defs>)";
  for (std::size_t i = 0; i < kInstances; ++i) {
    content += R"(<use href="#t"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_TRUE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kInstances + 1));
  EXPECT_THAT(tree.nodes[1].worldBounds, Optional(testing::_));
  EXPECT_THAT(tree.nodes.back().worldBounds, Optional(testing::_));
}

// The result is a snapshot

TEST(AccessibilitySystemTests, TreeReflectsTheDocumentWhenComputed) {
  AccessibilityTree before;
  AccessibilityTree after;
  {
    SVGDocument document = instantiateSubtree(R"(<g id="a" role="button" aria-label="Old"/>)");
    before = ComputeAccessibilityTree(document);
    SVGElement element = *document.querySelector("#a");
    element.setAttribute("aria-label", "New");
    element.setAttribute("aria-pressed", "true");
    after = ComputeAccessibilityTree(document);
  }
  EXPECT_THAT(Print(before), Eq(R"(
graphics-document ""
  button "Old" #a
)"));
  EXPECT_THAT(Print(after), Eq(R"(
graphics-document ""
  button "New" #a aria-pressed="true"
)"));
  EXPECT_THAT(before.nodes[0].children, ElementsAre(1));
  EXPECT_THAT(before.nodes[1].parent, Optional(0u));
}

// Hostile input

TEST(AccessibilitySystemTests, DeepNestingWithNamesFromContent) {
  constexpr std::size_t kDepth = 200;
  std::string content;
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += R"(<g role="heading">)";
  }
  content += "<text>x</text>";
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "</g>";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_TRUE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kDepth + 2));
  EXPECT_THAT(tree.nodes[1].name, Eq("x"));
  EXPECT_THAT(tree.nodes.back().parent, Optional(kDepth));
}

TEST(AccessibilitySystemTests, ManyNamesFromTheSameLargeElementAreBounded) {
  constexpr std::size_t kCount = 3000;
  std::string content = R"(<g id="all">)";
  for (std::size_t i = 0; i < kCount; ++i) {
    content += "<g><title>some text</title></g>";
  }
  content += "</g>";
  for (std::size_t i = 0; i < kCount; ++i) {
    content += R"(<g aria-labelledby="all all"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(2 * kCount + 2));
  EXPECT_THAT(TotalTextSize(tree), Le(std::size_t{8} << 20));
}

TEST(AccessibilitySystemTests, LongIdListsAreBounded) {
  std::string idList;
  for (int i = 0; i < 2000; ++i) {
    idList += "a b ";
  }
  std::string content = R"(<g id="a" aria-label="A"/><g id="b" aria-label="B"/>)";
  for (int i = 0; i < 100; ++i) {
    content += R"(<g role="img" aria-labelledby=")" + idList + R"("/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(103));
  EXPECT_THAT(tree.nodes[3].name, Eq("A B"));
}

TEST(AccessibilitySystemTests, ReusedLongTitlesAreBounded) {
  std::string content =
      R"(<defs><g id="g"><title>)" + std::string(20000, 'x') + "</title></g></defs>";
  for (int i = 0; i < 1000; ++i) {
    content += R"(<use href="#g"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(1001));
  EXPECT_THAT(TotalTextSize(tree), Le(std::size_t{8} << 20));
}

// Built through the DOM, because the parser limits the depth.
TEST(AccessibilitySystemTests, DeepNestingWithInheritedTitleLanguage) {
  constexpr std::size_t kDepth = 4000;
  SVGDocument document;
  document.setCanvasSize(16, 16);
  document.setUserLanguages({"nl"});
  SVGElement parent = document.svgElement();
  parent.setAttribute("lang", "nl");
  for (std::size_t i = 1; i <= kDepth; ++i) {
    SVGGElement group = SVGGElement::Create(document);
    ASSERT_TRUE(parent.appendChild(group).has_value());
    SVGTitleElement noLanguage = SVGTitleElement::Create(document);
    noLanguage.setAttribute("lang", "");
    ASSERT_TRUE(noLanguage.setTextContent("no language").has_value());
    ASSERT_TRUE(group.appendChild(noLanguage).has_value());
    SVGTitleElement inherited = SVGTitleElement::Create(document);
    ASSERT_TRUE(inherited.setTextContent("inherited " + std::to_string(i)).has_value());
    ASSERT_TRUE(group.appendChild(inherited).has_value());
    parent = group;
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(document);
  EXPECT_TRUE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kDepth + 1));
  for (std::size_t i = 1; i <= kDepth; ++i) {
    ASSERT_THAT(tree.nodes[i].name, Eq("inherited " + std::to_string(i)));
    ASSERT_THAT(tree.nodes[i].parent, Optional(i - 1));
  }
}

// The instance comes before its source, so the ancestors of the source are not visited yet.
TEST(AccessibilitySystemTests, InstanceUsesTheLanguageAroundItsSource) {
  EXPECT_THAT(TreeForLanguages({"nl"}, R"(
      <g lang="de"><use href="#star"/></g>
      <defs lang="nl"><g><g id="star">
        <title lang="">*</title>
        <title>Ster</title>
      </g></g></defs>)"),
              Eq(R"(
graphics-document ""
  group "Ster" #star
)"));
}

TEST(AccessibilitySystemTests, NestedTitlesAreBounded) {
  constexpr std::size_t kDepth = 200;
  constexpr std::size_t kTextSize = 250000;
  std::string content;
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "<title>";
  }
  content += std::string(kTextSize, 'x');
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "</title>";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(1));
  EXPECT_THAT(tree.nodes[0].name, SizeIs(kTextSize));
}

TEST(AccessibilitySystemTests, ReferencesToATitleWithManyEmptyElementsAreBounded) {
  constexpr std::size_t kCount = 5000;
  std::string content = R"(<title id="t">)";
  for (std::size_t i = 0; i < kCount; ++i) {
    content += "<b/>";
  }
  content += "x</title>";
  for (std::size_t i = 0; i < kCount; ++i) {
    content += R"(<g aria-labelledby="t"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kCount + 1));
  EXPECT_THAT(tree.nodes[1].name, Eq("x"));
}

// The chain is hidden, so that only one name follows it and the limit for work is not reached.
TEST(AccessibilitySystemTests, ChainsOfOwnedOptionsAreBounded) {
  constexpr std::size_t kLinks = 1000;
  std::string content = R"(<g display="none"><g id="list" role="listbox" aria-owns="o0"/>)";
  for (std::size_t i = 0; i < kLinks; ++i) {
    content += R"(<g id="o)" + std::to_string(i) + R"(" role="option" aria-selected="true">)" +
               (i == 0 ? "<text>first</text>" : "") + R"(<g role="listbox" aria-owns="o)" +
               std::to_string(i + 1) + R"("/></g>)";
  }
  content += R"(<g id="o)" + std::to_string(kLinks) +
             R"(" role="option" aria-selected="true" aria-label="last"/></g>
      <g role="button" aria-labelledby="list"/>)";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(2));
  EXPECT_THAT(tree.nodes[1].name, Eq("first"));
}

// Every reference searches the whole list again.
TEST(AccessibilitySystemTests, ReferencesToALargeListBoxAreBounded) {
  constexpr std::size_t kOptions = 2000;
  constexpr std::size_t kReferences = 500;
  std::string content = R"(<g id="list" role="listbox">)";
  for (std::size_t i = 0; i < kOptions; ++i) {
    content += R"(<g role="option"/>)";
  }
  content += R"(<g role="option" aria-selected="true" aria-label="last"/></g>)";
  for (std::size_t i = 0; i < kReferences; ++i) {
    content += R"(<g role="img" aria-labelledby="list"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kOptions + kReferences + 3));
  EXPECT_THAT(tree.nodes[kOptions + 3].name, Eq("last"));
  EXPECT_THAT(tree.nodes.back().name, Eq(""));
}

// The space collapses, so that only the limit for text nodes is reached.
TEST(AccessibilitySystemTests, TextNodesInInstancesAreBounded) {
  constexpr std::size_t kTextNodes = 3000;
  constexpr std::size_t kInstances = 100;
  std::string content = R"(<text id="t">)";
  for (std::size_t i = 0; i < kTextNodes; ++i) {
    content += " <!-- -->";
  }
  content += "a</text>";
  for (std::size_t i = 0; i < kInstances; ++i) {
    content += R"(<use href="#t"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kInstances + 2));
  EXPECT_THAT(tree.nodes[2].name, Eq("a"));
  EXPECT_THAT(tree.nodes.back().name, Eq(""));
}

TEST(AccessibilitySystemTests, LongIdsInInstancesAreBounded) {
  constexpr std::size_t kInstances = 100;
  std::string content =
      R"(<defs><g id="a" role="img"><g id=")" + std::string(100000, 'x') + R"("/></g></defs>)";
  for (std::size_t i = 0; i < kInstances; ++i) {
    content += R"(<use href="#a"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(kInstances + 1));
}

TEST(AccessibilitySystemTests, LongMissingIdsInNestedInstancesAreBounded) {
  constexpr std::size_t kDepth = 30;
  const std::string reference = R"(<rect aria-labelledby=")" + std::string(100000, 'x') + R"("/>)";
  std::string content = R"(<defs><g id="g0">)" + reference + reference + reference + "</g>";
  for (std::size_t i = 1; i <= kDepth; ++i) {
    content += R"(<g id="g)" + std::to_string(i) + R"("><use href="#g)" + std::to_string(i - 1) +
               R"("/></g>)";
  }
  content += R"(</defs><use href="#g)" + std::to_string(kDepth) + R"("/>)";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(1));
}

TEST(AccessibilitySystemTests, BoundsOfManyDeepTextPartsAreBounded) {
  constexpr std::size_t kDepth = 150;
  std::string content = "<text>";
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "<tspan>";
  }
  for (std::size_t i = 0; i < 2000; ++i) {
    content += "<tspan/>";
  }
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "</tspan>";
  }
  content += "</text>";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  EXPECT_THAT(tree.nodes, SizeIs(2));
}

// The work limit is reached between the inner part, which is measured first, and the outer one.
TEST(AccessibilitySystemTests, UnmeasuredTextPartDoesNotTakeTheBoundsOfAnInnerPart) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::size_t kDepth = 148;
  std::string content = R"(<text>a <tspan aria-label="outer">b)";
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "<tspan>";
  }
  content += R"(<tspan aria-label="inner">c)";
  for (std::size_t i = 0; i < 1700; ++i) {
    content += "<tspan/>";
  }
  content += "</tspan>";
  for (std::size_t i = 0; i < kDepth; ++i) {
    content += "</tspan>";
  }
  content += "</tspan></text>";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  std::vector<std::string> measured;
  for (const AccessibilityNode& node : tree.nodes) {
    if (node.role == AccessibilityRole::Group && node.worldBounds) {
      measured.push_back(node.name);
    }
  }
  EXPECT_THAT(measured, testing::ElementsAre("a outer", "inner")) << tree;
}

// One layout takes about two thirds of the limit. The last instance is measured first.
TEST(AccessibilitySystemTests, LayoutsOfReusedTextShareOneWorkLimit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::string content = R"(<defs><text id="t">x)" + GroupsOfEmptySpans(11) + R"(</text></defs>
      <g aria-label="group"><rect width="5" height="6"/><use href="#t"/></g>
      <use href="#t"/>)";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(4));
  EXPECT_THAT(tree.nodes[1].worldBounds, Optional(BoxEq(Vector2d(0, 0), Vector2d(5, 6))));
  EXPECT_THAT(tree.nodes[2].worldBounds, Eq(std::nullopt));
  EXPECT_THAT(tree.nodes[3].worldBounds, Optional(testing::_));
}

// One layout of the long text takes more than the limit. Its instance is last, so it is measured
// first.
TEST(AccessibilitySystemTests, ReusedTextOverTheWorkLimitLeavesTheBoundsOfOthers) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const std::string content = R"(<defs><text id="label">label</text><text id="long">long)" +
                              GroupsOfEmptySpans(20) + R"(</text></defs>
      <use href="#label"/>
      <use href="#long"/>)";
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(3));
  EXPECT_THAT(tree.nodes[1].name, Eq("label"));
  EXPECT_THAT(tree.nodes[1].worldBounds, Optional(testing::_));
  EXPECT_THAT(tree.nodes[2].name, Eq("long"));
  EXPECT_THAT(tree.nodes[2].worldBounds, Eq(std::nullopt));
}

TEST(AccessibilitySystemTests, BoundsOfInstancesShareOneWorkLimit) {
  constexpr std::size_t kPoints = 50000;
  constexpr std::size_t kInstances = 60;
  std::string content = R"(<defs><path id="p" d="M0 0)";
  for (std::size_t i = 0; i < kPoints; ++i) {
    content += "L5 6";
  }
  content += R"("/></defs>)";
  for (std::size_t i = 0; i < kInstances; ++i) {
    content += R"(<use href="#p" aria-label="use"/>)";
  }
  const AccessibilityTree tree = ComputeAccessibilityTree(instantiateSubtree(content));
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(kInstances + 1));
  const auto measured = std::ranges::count_if(tree.nodes, [](const AccessibilityNode& node) {
    return node.role == AccessibilityRole::GraphicsObject && node.worldBounds.has_value();
  });
  EXPECT_THAT(measured,
              testing::AllOf(testing::Gt(0), testing::Lt(static_cast<std::ptrdiff_t>(kInstances))));
}

TEST(AccessibilitySystemTests, TextOnPathsSharesOneWorkLimit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = instantiateSubtree(R"svg(
      <defs>
        <path id="short" d="M8 40 H120"/>
        <path id="longer" d="M8 40 H64 V56"/>
      </defs>
      <text><textPath href="#short" method="stretch">A</textPath></text>
      <text><textPath href="#longer" method="stretch">B</textPath></text>)svg");
  components::DocumentResourceFamilyBudget::Limits limits;
  limits.textPathMeasurementWorkUnits = 4;
  document.registry().ctx().get<components::DocumentResourceFamilyContext>().budget =
      std::make_shared<components::DocumentResourceFamilyBudget>(limits);

  const AccessibilityTree tree = ComputeAccessibilityTree(document);
  EXPECT_FALSE(tree.complete);
  ASSERT_THAT(tree.nodes, SizeIs(3));
  EXPECT_THAT(std::ranges::count_if(
                  tree.nodes.begin() + 1, tree.nodes.end(),
                  [](const AccessibilityNode& node) { return node.worldBounds.has_value(); }),
              Eq(1));
}

// Role characteristics

// https://www.w3.org/TR/graphics-aria-1.0/#role_definitions, unlike the WAI-ARIA 1.2 superclasses
TEST(AccessibilitySystemTests, GraphicsRolesSupportExpanded) {
  EXPECT_THAT(TreeOf(R"(
      <g role="graphics-document" aria-expanded="true"/>
      <g role="graphics-object" aria-expanded="true"/>
      <g role="graphics-symbol" aria-expanded="true"/>
      <g role="group" aria-expanded="true"/>
      <g role="img" aria-expanded="true"/>)"),
              Eq(R"(
graphics-document ""
  graphics-document "" aria-expanded="true"
  graphics-object "" aria-expanded="true"
  graphics-symbol "" aria-expanded="true"
  group ""
  img ""
)"));
}

// https://www.w3.org/TR/wai-aria-1.2/#namefromprohibited, where `presentation` is also listed.
TEST(AccessibilitySystemTests, RolesThatCannotBeNamed) {
  EXPECT_THAT(RolesWhere([](const components::RoleTraits& traits) {
                return traits.nameFrom == components::NameFrom::Prohibited;
              }),
              ElementsAre("caption", "code", "deletion", "emphasis", "generic", "insertion",
                          "paragraph", "strong", "subscript", "superscript"));
}

// https://www.w3.org/TR/wai-aria-1.2/#tree_exclusion and
// https://www.w3.org/TR/graphics-aria-1.0/#graphics-symbol
TEST(AccessibilitySystemTests, RolesWithPresentationalChildren) {
  EXPECT_THAT(RolesWhere([](const components::RoleTraits& traits) {
                return traits.childrenPresentational;
              }),
              ElementsAre("button", "checkbox", "graphics-symbol", "img", "menuitemcheckbox",
                          "menuitemradio", "meter", "option", "progressbar", "radio", "scrollbar",
                          "separator", "slider", "switch", "tab"));
}

TEST(AccessibilitySystemTests, AriaTraits) {
  using components::AriaAttribute;
  using components::NameFrom;
  using components::RoleTraits;
  using components::TraitsOf;

  EXPECT_THAT(TraitsOf(AccessibilityRole::Treeitem),
              testing::AllOf(
                  Field("nameFrom", &RoleTraits::nameFrom, Eq(NameFrom::Contents)),
                  Field("childrenPresentational", &RoleTraits::childrenPresentational, Eq(false))));
  EXPECT_TRUE(TraitsOf(AccessibilityRole::Treeitem)
                  .supportedNonGlobalAttributes.contains(AriaAttribute::Level));
  EXPECT_FALSE(TraitsOf(AccessibilityRole::Treeitem)
                   .supportedNonGlobalAttributes.contains(AriaAttribute::Sort));
  EXPECT_THAT(components::ParseAriaAttribute("aria-valuetext"), Optional(AriaAttribute::Valuetext));
  EXPECT_THAT(components::NameOf(AriaAttribute::Valuetext), Eq("aria-valuetext"));
  EXPECT_THAT(components::ParseAriaAttribute("aria-"), Eq(std::nullopt));
}

}  // namespace donner::svg
