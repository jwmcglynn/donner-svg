#include "donner/script/StyleSheetRules.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

using testing::Eq;
using testing::Optional;
using testing::ResultOf;

namespace donner::script {
namespace {

using Type = StyleSheetRule::Type;

std::vector<std::string> TextsOf(const std::vector<StyleSheetRule>& rules) {
  std::vector<std::string> result;
  for (const StyleSheetRule& rule : rules) {
    result.push_back(rule.cssText());
  }
  return result;
}

std::string TextOfRule(std::string_view text) {
  const std::optional<StyleSheetRule> rule = StyleSheetRule::Parse(text);
  return rule ? rule->cssText() : "(not valid)";
}

TEST(StyleSheetRulesTest, ReadsTheRulesOfASheet) {
  EXPECT_THAT(
      TextsOf(StyleSheetRule::ParseAll(R"(
                @import "a.css";
                /* comment */ a >
                b { fill:red; stroke : blue }
                @font-face { font-family: x }
                @media print { a { fill: red } }
              )")),
      testing::ElementsAre("@import \"a.css\";", "a > b { fill: red; stroke: blue; }",
                           "@font-face { font-family: x }", "@media print { a { fill: red } }"));
}

TEST(StyleSheetRulesTest, LeavesOutRulesThatAreNotValid) {
  EXPECT_THAT(TextsOf(StyleSheetRule::ParseAll("a { } 1 { } @import 1; b { }")),
              testing::ElementsAre("a { }", "b { }"));
}

/// Rules that are not valid also do not keep an import from being valid.
TEST(StyleSheetRulesTest, LeavesOutUnknownAtRules) {
  EXPECT_THAT(TextsOf(StyleSheetRule::ParseAll(
                  " @charset 'x'; @unknown a { } @media print; @import 'a'; @layer b { }")),
              testing::ElementsAre("@import \"a\";", "@layer b { }"));
}

TEST(StyleSheetRulesTest, ASingleRuleHasNothingAfterIt) {
  EXPECT_THAT(TextOfRule(" a { fill: red } "), Eq("a { fill: red; }"));
  EXPECT_THAT(TextOfRule("a { } b { }"), Eq("(not valid)"));
  EXPECT_THAT(TextOfRule("a"), Eq("(not valid)"));
  EXPECT_THAT(TextOfRule(""), Eq("(not valid)"));
}

TEST(StyleSheetRulesTest, KnowsTheKindOfARule) {
  const auto hasType = [](Type type) {
    return Optional(testing::Property("type", &StyleSheetRule::type, Eq(type)));
  };
  EXPECT_THAT(StyleSheetRule::Parse("a { }"), hasType(Type::Style));
  EXPECT_THAT(StyleSheetRule::Parse("@IMPORT 'a';"), hasType(Type::Import));
  EXPECT_THAT(StyleSheetRule::Parse("@media all { }"), hasType(Type::Media));
  EXPECT_THAT(StyleSheetRule::Parse("@keyframes a { }"), hasType(Type::Keyframes));
  EXPECT_THAT(StyleSheetRule::Parse("@layer a { }"), hasType(Type::Other));
  EXPECT_THAT(StyleSheetRule::Parse("@import 'a' { }"), Eq(std::nullopt));
}

TEST(StyleSheetRulesTest, ReadsTheUrlAndTheMediaOfAnImport) {
  const auto isImport = [](const char* url, const char* media) {
    return Optional(
        testing::AllOf(testing::Property("importUrl", &StyleSheetRule::importUrl, Eq(url)),
                       testing::Property("importMedia", &StyleSheetRule::importMedia, Eq(media))));
  };
  EXPECT_THAT(StyleSheetRule::Parse("@import 'a.css';"), isImport("a.css", ""));
  EXPECT_THAT(StyleSheetRule::Parse("@import url(a.css) print;"), isImport("a.css", "print"));
  EXPECT_THAT(StyleSheetRule::Parse("@import url('a.css') layer(x) supports(fill: red) print, tv;"),
              isImport("a.css", "print, tv"));
}

TEST(StyleSheetRulesTest, SetSelectorAcceptsOnlyASelector) {
  std::optional<StyleSheetRule> rule = StyleSheetRule::Parse("a { fill: red }");
  ASSERT_THAT(rule, testing::Ne(std::nullopt));
  for (const char* text : {"", "1", "b { } c", "b { fill: blue } c", "@media print", "b /*", "b '",
                           "b[c", "b,", "b }", "b {", "b { } /*"}) {
    EXPECT_FALSE(rule->setSelector(text)) << text;
  }
  EXPECT_THAT(rule->cssText(), Eq("a { fill: red; }"));
  EXPECT_TRUE(rule->setSelector(" b , .c "));
  EXPECT_THAT(rule->cssText(), Eq("b , .c { fill: red; }"));
}

/// The sheet is written back when a script changes one rule, so nothing may get lost.
TEST(StyleSheetRulesTest, ChangedDeclarationsKeepTheRulesInside) {
  std::optional<StyleSheetRule> rule =
      StyleSheetRule::Parse("a { fill: red; & b { stroke: red } @media print { fill: blue } }");
  ASSERT_THAT(rule, testing::Ne(std::nullopt));
  InlineStyle style = rule->declarations();
  EXPECT_TRUE(style.set("fill", "green", false));
  rule->setDeclarations(style);
  EXPECT_THAT(rule->toText(), Eq("a{fill: green;& b { stroke: red }@media print { fill: blue }}"));
}

TEST(StyleSheetRulesTest, TextIsReadAsTheSameRules) {
  const char* const kText = R"(@layer a, b; @namespace svg url(http://www.w3.org/2000/svg);
      a\.b[c="}"] { --x: { ; }; font: 12px 'a\'b'; fill: none; fill: 1 } @scope (.x) { y })";
  const std::vector<StyleSheetRule> rules = StyleSheetRule::ParseAll(kText);
  EXPECT_THAT(rules, testing::SizeIs(4));
  std::string text;
  for (const StyleSheetRule& rule : rules) {
    text += rule.toText() + "\n";
  }
  std::string again;
  for (const StyleSheetRule& rule : StyleSheetRule::ParseAll(text)) {
    again += rule.toText() + "\n";
  }
  EXPECT_THAT(again, Eq(text));
  EXPECT_THAT(TextsOf(StyleSheetRule::ParseAll(text)), Eq(TextsOf(rules)));
}

/// No rule may take in the rule after it when the sheet is written again.
TEST(StyleSheetRulesTest, RulesEndWithTheirText) {
  for (const char* text : {
           "a { --x: /url(a b)* }",
           "a { --x: <url(a b)!-- }",
           "a { fill: red; --x: 'b\n }",
           "a { --x: \\\n }",
           "@layer a\\ ;",
           "@import 'x' \\\n;",
           "@media print url(a b) { }",
           ".a\\  { }",
           "a { & b { } @layer c\\ ; }",
           "a { --x: ( }",
           "a { --x: 'b",
           "a { /*",
       }) {
    SCOPED_TRACE(text);
    const std::optional<StyleSheetRule> rule = StyleSheetRule::Parse(text);
    ASSERT_THAT(rule, testing::Ne(std::nullopt));
    const std::vector<StyleSheetRule> both = StyleSheetRule::ParseAll(rule->toText() + "z { }");
    ASSERT_THAT(both, testing::SizeIs(2));
    EXPECT_THAT(both.front().toText(), Eq(rule->toText()));
    EXPECT_THAT(both.back().selector(), Eq("z"));
  }
}

/// Text that is not valid must not become valid when the sheet is written again.
TEST(StyleSheetRulesTest, BadTokensStay) {
  const std::optional<StyleSheetRule> rule =
      StyleSheetRule::Parse("a { fill: none url(a b); stroke: red 'x\n; r: 1px }");
  ASSERT_THAT(rule, testing::Ne(std::nullopt));
  EXPECT_THAT(rule->toText(), testing::HasSubstr("fill:none url(();"));
  EXPECT_THAT(rule->cssText(), testing::Not(testing::HasSubstr("fill")));
  EXPECT_THAT(TextOfRule("@media print url(a b) { }"), Eq("@media print url(() { }"));
}

/// Declarations after a nested rule win over those in the rule, so they must stay after it.
TEST(StyleSheetRulesTest, DeclarationsStayAfterNestedRules) {
  const std::optional<StyleSheetRule> rule =
      StyleSheetRule::Parse("a { r: 1px; & { fill: blue } fill: green }");
  ASSERT_THAT(rule, testing::Ne(std::nullopt));
  EXPECT_THAT(rule->toText(), Eq("a{r:1px;& { fill: blue }fill:green;}"));
  EXPECT_THAT(rule->declarations().toText(), Eq("r: 1px;"));
}

/// The parser ignores these rules, so they do not separate the declarations.
TEST(StyleSheetRulesTest, RulesThatAreNotValidDoNotEndTheDeclarations) {
  EXPECT_THAT(TextOfRule("a { @foo; fill: red; :::x { } @import 'b'; r: 1px }"),
              Eq("a { fill: red; r: 1px; }"));
}

/// The parser counts spaces, so the text of a rule must not have more of them than it had before.
TEST(StyleSheetRulesTest, LongRuleWithoutSpacesStays) {
  std::string text = "a{";
  for (int i = 0; i < 4000; ++i) {
    text += "--a" + std::to_string(i) + ":1;";
  }
  text.back() = '}';
  const std::vector<StyleSheetRule> rules = StyleSheetRule::ParseAll(text);
  ASSERT_THAT(rules, testing::SizeIs(1));
  EXPECT_THAT(rules.front().toText(), Eq(text));
}

/// The parser does not use the import after the long rule, so a change must not turn it on.
TEST(StyleSheetRulesTest, RuleOverALimitEndsTheImports) {
  std::string text = "a { --x: ";
  for (int i = 0; i < 10'000; ++i) {
    text += "1 ";
  }
  EXPECT_THAT(TextsOf(StyleSheetRule::ParseAll(text + "} @import 'b'; c { }")),
              testing::ElementsAre("c { }"));
}

TEST(StyleSheetRulesTest, LeavesOutImportsThatComeTooLate) {
  EXPECT_THAT(TextsOf(StyleSheetRule::ParseAll(
                  "@layer x; @import 'a'; @layer y; @import 'b'; b { } @namespace 'c';")),
              testing::ElementsAre("@layer x;", "@import \"a\";", "@layer y;", "b { }"));
}

TEST(StyleSheetRulesTest, ImportsStayBeforeTheOtherRules) {
  using Order = StyleSheetRule::Order;
  const auto placesOf = [](Order order) {
    std::vector<std::size_t> places;
    for (std::size_t i = 0; i <= 5; ++i) {
      std::vector<Order> rules = {Order::LayerStatement, Order::Import, Order::Import,
                                  Order::Namespace, Order::Other};
      rules.insert(rules.begin() + static_cast<std::ptrdiff_t>(i), order);
      if (IsValidOrder(rules)) {
        places.push_back(i);
      }
    }
    return places;
  };
  EXPECT_THAT(placesOf(Order::Import), testing::ElementsAre(1, 2, 3));
  EXPECT_THAT(placesOf(Order::Namespace), testing::ElementsAre(3, 4));
  EXPECT_THAT(placesOf(Order::Other), testing::ElementsAre(4, 5));
  EXPECT_THAT(placesOf(Order::LayerStatement), testing::ElementsAre(0, 1, 3, 4, 5));
}

TEST(StyleSheetRulesTest, SplitsMediaQueries) {
  EXPECT_THAT(SplitMediaQueries(" print,  (width: calc(1px, 2px)) and tv "),
              testing::ElementsAre("print", "(width: calc(1px, 2px)) and tv"));
  EXPECT_THAT(SplitMediaQueries(""), testing::IsEmpty());
}

/// In a `style` attribute, a length without a unit is in pixels. In a style sheet it is an error.
TEST(StyleSheetRulesTest, LengthNeedsAUnit) {
  const std::optional<StyleSheetRule> rule =
      StyleSheetRule::Parse("a { width: 100; height: 100px }");
  ASSERT_THAT(rule, testing::Ne(std::nullopt));
  EXPECT_THAT(rule->cssText(), Eq("a { height: 100px; }"));
}

}  // namespace
}  // namespace donner::script
