#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/script/DomBindings.h"
#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/properties/PropertyRegistry.h"

using testing::Eq;

namespace donner::script {
namespace {

constexpr std::string_view kFunctions =
    "const ns = 'http://www.w3.org/2000/svg';"
    "const byId = (id) => document.getElementById(id);"
    "const nameOfError = (f) => { try { f(); return 'none'; } catch (e) { return e.name; } };"
    "const texts = (sheet) => sheet.cssRules.map((rule) => rule.cssText).join(' ');"
    "const s = byId('s'), sheet = s?.sheet;";

class StyleSheetTest : public DomBindingsTest {
protected:
  void loadSheet(std::string_view css, ScriptOptions options = TestOptions()) {
    load("<style id=\"s\">" + std::string(css) + R"(</style><rect id="r" class="c"/>)",
         std::move(options));
    ASSERT_THAT(run(kFunctions), Eq(std::nullopt));
  }

  svg::SVGStyleElement styleElement() {
    return document->querySelector("#s")->cast<svg::SVGStyleElement>();
  }

  /// Value of `fill` that applies to the rectangle.
  std::string fill() {
    const auto paint = document->querySelector("#r")->getComputedStyle().fill.get();
    return testing::PrintToString(paint);
  }
};

/// Expressions with this document. The variable `s` is the element, and `sheet` its style sheet.
class StyleSheetExpressionTest : public StyleSheetTest,
                                 public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    svg::SVGDocument::Settings settings;
    settings.documentUrl = "https://example.com/dir/a.svg";
    load(R"svg(<style id="s" media="print, (min-width: 1px)" title="t">
           @import url("b.css") screen;
           rect { fill: red; stroke: blue }
           @media print { rect { fill: blue } }
         </style><style id="empty"/><style id="other" type="text/x">a { }</style><g id="g"/>)svg",
         TestOptions(), std::move(settings));
    ASSERT_THAT(run(kFunctions), Eq(std::nullopt));
  }
};

TEST_P(StyleSheetExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Sheet, StyleSheetExpressionTest,
    testing::Values(
        ExpressionCase{"Class",
                       "[sheet instanceof CSSStyleSheet, sheet instanceof StyleSheet, sheet]",
                       "true,true,[object Object]"},
        ExpressionCase{"SameObject", "s.sheet === sheet", "true"},
        ExpressionCase{"OnlyStyleElements", "'sheet' in byId('g')", "false"},
        ExpressionCase{"NullIfNotCss", "byId('other').sheet", "null"},
        ExpressionCase{"NullOutsideTheDocument", "document.createElementNS(ns, 'style').sheet",
                       "null"},
        ExpressionCase{"Empty", "byId('empty').sheet.cssRules.length", "0"},
        ExpressionCase{"ReadOnly", "(s.sheet = null, s.sheet === sheet)", "true"},
        ExpressionCase{"Type", "sheet.type", "text/css"},
        ExpressionCase{"Title", "[sheet.title, byId('empty').sheet.title === null]", "t,true"},
        ExpressionCase{"Owner", "[sheet.ownerNode === s, sheet.ownerRule, sheet.href]", "true,,"},
        ExpressionCase{"NoParent", "sheet.parentStyleSheet", "null"},
        ExpressionCase{"Media",
                       "[sheet.media.length, sheet.media.item(1), sheet.media.item(2),"
                       " sheet.media.mediaText].join('|')",
                       "2|(min-width: 1px)||print, (min-width: 1px)"},
        ExpressionCase{"OfDocument",
                       "[document.styleSheets.length, document.styleSheets[0] === sheet,"
                       " document.styleSheets.item(1).ownerNode.id, document.styleSheets.item(2),"
                       " document.styleSheets instanceof StyleSheetList]",
                       "2,true,empty,,true"},
        ExpressionCase{"CannotBeConstructed",
                       "[CSSStyleSheet, CSSRule, CSSRuleList, MediaList].map("
                       "    (c) => nameOfError(() => new c()))",
                       "TypeError,TypeError,TypeError,TypeError"},
        ExpressionCase{
            "FunctionsNeedTheirObject",
            "[StyleSheet, CSSStyleSheet, CSSRule, CSSStyleRule, CSSImportRule].map((c) =>"
            "    Object.entries(Object.getOwnPropertyDescriptors(c.prototype))"
            "        .filter(([name, d]) => d.get || (name !== 'constructor' && "
            "!name.includes('_')))"
            "        .every(([name, d]) => [{}, s, s.style, null].every((o) =>"
            "            nameOfError(() => (d.get ?? d.value).call(o, 0)) === 'TypeError')))",
            "true,true,true,true,true"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Rules, StyleSheetExpressionTest,
    testing::Values(
        ExpressionCase{"List",
                       "[sheet.cssRules instanceof CSSRuleList, sheet.cssRules === sheet.cssRules,"
                       " sheet.cssRules.length, sheet.cssRules.item(3)]",
                       "true,true,3,"},
        ExpressionCase{"SameObject",
                       "[...sheet.cssRules].every((rule, i) => rule === sheet.cssRules.item(i)"
                       "    && rule.parentStyleSheet === sheet && rule.parentRule === null)",
                       "true"},
        ExpressionCase{"Types", "sheet.cssRules.map((rule) => rule.type)", "3,1,4"},
        ExpressionCase{"TypeConstants", "[CSSRule.STYLE_RULE, sheet.cssRules[0].IMPORT_RULE]",
                       "1,3"},
        ExpressionCase{"Text", "texts(sheet)",
                       "@import url(\"b.css\") screen; rect { fill: red; stroke: blue; } "
                       "@media print { rect { fill: blue } }"},
        ExpressionCase{"TextCannotBeSet",
                       "(sheet.cssRules[1].cssText = 'a { }', sheet.cssRules[1].cssText)",
                       "rect { fill: red; stroke: blue; }"},
        ExpressionCase{"StyleRule",
                       "((r) => [r instanceof CSSStyleRule, r instanceof CSSRule, r.selectorText,"
                       " r.style === r.style, r.style instanceof CSSStyleDeclaration])"
                       "(sheet.cssRules[1])",
                       "true,true,rect,true,true"},
        ExpressionCase{"Style",
                       "((r) => [r.style.length, r.style.fill, r.style.getPropertyValue('stroke'),"
                       " r.style.item(1), r.style.cssText])(sheet.cssRules[1])",
                       "2,red,blue,stroke,fill: red; stroke: blue;"},
        ExpressionCase{"OtherRuleIsNoStyleRule",
                       "[sheet.cssRules[2] instanceof CSSStyleRule, 'style' in sheet.cssRules[2]]",
                       "false,false"},
        ExpressionCase{"StyleRuleFunctionsNeedAStyleRule",
                       "['selectorText', 'style'].map((name) => nameOfError(() =>"
                       "    Object.getOwnPropertyDescriptor(CSSStyleRule.prototype, name)"
                       "        .get.call(sheet.cssRules[0])))",
                       "TypeError,TypeError"},
        ExpressionCase{"ScriptCanBreakOnlyTheList",
                       "(sheet.cssRules.length = 0, sheet.insertRule('a { }', 3),"
                       " sheet.cssRules.length)",
                       "4"},
        ExpressionCase{"FrozenListStays",
                       "(Object.freeze(sheet.cssRules), sheet.deleteRule(0), sheet.deleteRule(1),"
                       " nameOfError(() => sheet.deleteRule(1)))",
                       "IndexSizeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Import, StyleSheetExpressionTest,
    testing::Values(ExpressionCase{"Rule",
                                   "((r) => [r instanceof CSSImportRule, r.href, r.media.mediaText,"
                                   " r.styleSheet === r.styleSheet])(sheet.cssRules[0])",
                                   "true,b.css,screen,true"},
                    ExpressionCase{
                        "Sheet",
                        "((i) => [i instanceof CSSStyleSheet, i.href, i.ownerNode, i.media.length,"
                        " i.parentStyleSheet === sheet, i.ownerRule === sheet.cssRules[0],"
                        " i.disabled, i.title])(sheet.cssRules[0].styleSheet)",
                        "true,https://example.com/dir/b.css,,1,true,true,false,"},
                    ExpressionCase{"RulesAreNotAvailable",
                                   "((i) => [() => i.cssRules, () => i.insertRule('a { }'),"
                                   " () => i.deleteRule(0), () => { i.disabled = true; }]"
                                   "    .map(nameOfError))(sheet.cssRules[0].styleSheet)",
                                   "SecurityError,SecurityError,SecurityError,NotSupportedError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Changes, StyleSheetExpressionTest,
    testing::Values(
        ExpressionCase{"InsertAtTheStart",
                       "[nameOfError(() => sheet.insertRule('a { }')), sheet.cssRules.length]",
                       "HierarchyRequestError,3"},
        ExpressionCase{"Insert",
                       "[sheet.insertRule('a { fill: 1; stroke: none }', 1),"
                       " sheet.cssRules[1].cssText, sheet.cssRules.length]",
                       "1,a { stroke: none; },4"},
        ExpressionCase{
            "InsertErrors",
            "[['a { }', 4], ['a', 1], ['a { } b { }', 1], ['', 1], ['@import \"c\";', 2],"
            " ['@namespace \"c\";', 1]].map("
            "    ([text, index]) => nameOfError(() => sheet.insertRule(text, index)))",
            "IndexSizeError,SyntaxError,SyntaxError,SyntaxError,HierarchyRequestError,"
            "InvalidStateError"},
        ExpressionCase{"InsertNeedsText", "nameOfError(() => sheet.insertRule())", "TypeError"},
        ExpressionCase{"Delete",
                       "((rule) => [sheet.deleteRule(1), sheet.cssRules.length,"
                       " rule.parentStyleSheet, rule.cssText])(sheet.cssRules[1])",
                       ",2,,rect { fill: red; stroke: blue; }"},
        ExpressionCase{"DeleteErrors",
                       "[3, -1, NaN].map((i) => nameOfError(() => sheet.deleteRule(i)))",
                       "IndexSizeError,IndexSizeError,none"},
        ExpressionCase{"RemovedRuleCanBeChanged",
                       "((rule) => { sheet.deleteRule(1); rule.style.fill = 'green';"
                       " rule.selectorText = 'b'; return [rule.cssText, sheet.cssRules.length]; })"
                       "(sheet.cssRules[1])",
                       "b { fill: green; stroke: blue; },2"},
        ExpressionCase{
            "NamespaceStaysBeforeRules",
            "((sheet) => { sheet.insertRule('@namespace \"a\";'); sheet.insertRule('a { }',"
            " 1); return nameOfError(() => sheet.deleteRule(0)); })(byId('empty').sheet)",
            "InvalidStateError"},
        ExpressionCase{"Selector",
                       "((rule) => { rule.selectorText = 'a, b'; rule.selectorText = '1';"
                       " rule.selectorText = 'c { } d'; return rule.cssText; })(sheet.cssRules[1])",
                       "a, b { fill: red; stroke: blue; }"},
        ExpressionCase{"ClipAndWhiteSpaceCollapse",
                       "((rule) => { rule.style = 'clip: RECT(0 1PX auto 2px)';"
                       " rule.style.whiteSpaceCollapse = 'Preserve-Breaks';"
                       " return [rule.style.clip, rule.style.whiteSpaceCollapse, rule.cssText]"
                       "     .join('|'); })(sheet.cssRules[1])",
                       "rect(0px, 1px, auto, 2px)|preserve-breaks|rect { clip: rect(0px, 1px, auto,"
                       " 2px); white-space-collapse: preserve-breaks; }"},
        ExpressionCase{"UrlInARule",
                       "((rule) => { rule.style.fill = 'url( #a )';"
                       " return [rule.style.fill, rule.cssText].join('|'); })(sheet.cssRules[1])",
                       R"(url("#a")|rect { fill: url("#a"); stroke: blue; })"},
        ExpressionCase{"ShorthandInARule",
                       "((rule) => { rule.style = 'font-size: 5px; fill: red';"
                       " rule.style.font = '20px serif'; const text = rule.cssText;"
                       " rule.style.fontSize = '10px'; return [text, rule.cssText].join('|'); })"
                       "(sheet.cssRules[1])",
                       "rect { fill: red; font: 20px serif; }|"
                       "rect { fill: red; font: 20px serif; font-size: 10px; }"},
        ExpressionCase{"StyleText",
                       "((rule) => { rule.style = 'fill: green; width: 5'; return rule.cssText; })"
                       "(sheet.cssRules[1])",
                       "rect { fill: green; }"}),
    CaseName);

TEST_F(StyleSheetTest, ChangesApplyToTheDocument) {
  loadSheet("rect { fill: red }");
  const std::string red = fill();

  EXPECT_THAT(run("sheet.insertRule('.c { fill: blue }', 1);"), Eq(std::nullopt));
  const std::string blue = fill();
  EXPECT_THAT(blue, testing::Ne(red));

  EXPECT_THAT(run("const rule = sheet.cssRules[1]; rule.style.fill = 'red';"), Eq(std::nullopt));
  EXPECT_THAT(fill(), Eq(red));

  EXPECT_THAT(run("rule.style.fill = 'blue';"), Eq(std::nullopt));
  EXPECT_THAT(fill(), Eq(blue));

  EXPECT_THAT(run("rule.selectorText = 'circle';"), Eq(std::nullopt));
  EXPECT_THAT(fill(), Eq(red));

  EXPECT_THAT(run("rule.selectorText = 'rect'; sheet.deleteRule(0);"), Eq(std::nullopt));
  EXPECT_THAT(fill(), Eq(blue));

  EXPECT_THAT(run("sheet.disabled = true;"), Eq(std::nullopt));
  EXPECT_THAT(fill(), testing::AllOf(testing::Ne(red), testing::Ne(blue)));
}

TEST_F(StyleSheetTest, ChangedSheetStaysDisabled) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(evaluate("(sheet.disabled = true, sheet.insertRule('a { }'), sheet.disabled)"),
              Eq("true"));
}

/// SPEC: CSSOM has no function that writes a sheet to its element.
TEST_F(StyleSheetTest, ChangesDoNotWriteTheTextOfTheElement) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(run("sheet.insertRule('a { }'); sheet.cssRules[1].style.fill = 'blue';"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("s.textContent"), Eq("rect { fill: red }"));
  EXPECT_THAT(styleElement().contents(), Eq("rect { fill: red }"));
}

TEST_F(StyleSheetTest, NewTextGivesANewSheet) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(run("const rule = sheet.cssRules[0]; s.textContent = '.c { fill: blue }';"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("[s.sheet === sheet, texts(s.sheet), sheet.ownerNode, texts(sheet)]"),
              Eq("false,.c { fill: blue; },,rect { fill: red; }"));

  const std::string blue = fill();
  EXPECT_THAT(run("rule.style.fill = 'green'; sheet.insertRule('rect { fill: red }', 1);"
                  "sheet.disabled = true;"),
              Eq(std::nullopt));
  EXPECT_THAT(fill(), Eq(blue));
  EXPECT_THAT(evaluate("[texts(sheet), s.sheet.cssRules.length, s.sheet.disabled]"),
              Eq("rect { fill: green; } rect { fill: red; },1,false"));
}

/// Also setting the text that the element has replaces the rules that a script changed.
TEST_F(StyleSheetTest, TheSameTextResetsTheSheet) {
  for (const bool hasView : {false, true}) {
    SCOPED_TRACE(hasView);
    loadSheet("rect { fill: red }");
    std::optional<svg::source::SourceView> view;
    if (hasView) {
      view = openView();
    }
    const std::string red = fill();
    EXPECT_THAT(run("sheet.cssRules[0].style.fill = 'blue'; sheet.disabled = true;"
                    "s.textContent = s.textContent;"),
                Eq(std::nullopt));
    EXPECT_THAT(evaluate("[s.sheet === sheet, texts(s.sheet), s.sheet.disabled]"),
                Eq("false,rect { fill: red; },false"));
    EXPECT_THAT(fill(), Eq(red));
  }
}

TEST_F(StyleSheetTest, SheetOfARemovedElementHasNoOwner) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(evaluate("(s.remove(), [s.sheet, sheet.ownerNode, texts(sheet)])"),
              Eq(",,rect { fill: red; }"));
  EXPECT_THAT(
      evaluate("(document.documentElement.appendChild(s), [s.sheet === sheet, texts(s.sheet)])"),
      Eq("false,rect { fill: red; }"));
}

/// The parser has a limit for the selector of a nested rule together with the ones around it. It
/// drops such a rule and all rules after it.
TEST_F(StyleSheetTest, ChangeThatIsOverALimitIsRefused) {
  loadSheet("rect { fill: red }");
  const std::string red = fill();
  EXPECT_THAT(evaluate("(sheet.insertRule('a { }', 0), nameOfError(() => sheet.insertRule("
                       "    'a' + ', a'.repeat(99) + ' { b' + ', b'.repeat(99) + ' { } }', 0)))"),
              Eq("OperationError"));
  EXPECT_THAT(fill(), Eq(red));
  EXPECT_THAT(evaluate("[sheet.cssRules.length, sheet.cssRules.at(-1).cssText]"),
              Eq("2,rect { fill: red; }"));
}

/// One more space in each declaration would put the long rule over the limit of the parser.
TEST_F(StyleSheetTest, LargeSheetCanChange) {
  std::string css = ".a{}.b{";
  for (int i = 0; i < 3300; ++i) {
    css += "r:1px;";
  }
  loadSheet(css + "}.c{}");
  EXPECT_THAT(run("sheet.deleteRule(0); sheet.cssRules[1].selectorText = '.x';"), Eq(std::nullopt));
  EXPECT_THAT(evaluate("[sheet.cssRules.length, sheet.cssRules[1].selectorText]"), Eq("2,.x"));
}

TEST_F(StyleSheetTest, InsertedRuleDoesNotChangeTheNextOne) {
  loadSheet("rect { fill: red }");
  const std::string red = fill();
  EXPECT_THAT(run("sheet.insertRule('a { --x: /url(a b)* }'); sheet.insertRule('@layer a\\\\ ;');"
                  "sheet.insertRule('rect { fill: none url(a b) }', sheet.cssRules.length);"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("sheet.cssRules.length"), Eq("4"));
  EXPECT_THAT(fill(), Eq(red));
}

/// The list is an array that the script can change, which must not make `mediaText` larger.
TEST_F(StyleSheetTest, MediaTextDoesNotReadTheArray) {
  loadSheet("");
  EXPECT_THAT(run("s.setAttribute('media', 'print, tv');"), Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const m = sheet.media; m.length = 4294967295; m[0] = 'x';"
                       "  m.mediaText = 'y'; return [m.mediaText, sheet.media.mediaText]; })()"),
              Eq("print, tv,print, tv"));
}

TEST_F(StyleSheetTest, NamespacesStayWithOtherRules) {
  loadSheet("@layer a; @namespace b 'c';");
  EXPECT_THAT(evaluate("[nameOfError(() => sheet.insertRule(\"@namespace d 'e';\", 2)),"
                       " nameOfError(() => sheet.deleteRule(1)),"
                       " (sheet.deleteRule(0), nameOfError(() => sheet.deleteRule(0)))]"),
              Eq("InvalidStateError,InvalidStateError,none"));
}

TEST_F(StyleSheetTest, InvalidDeclarationsOfARuleChangeNothing) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(evaluate("(({style}) => { style.setProperty('--x', '}'); style.fill = 'url(a b)';"
                       "  const before = style.cssText; style.cssText = 'foo: }; r: 1px';"
                       "  return [before, style.cssText]; })(sheet.cssRules[0])"),
              Eq("fill: red;,r: 1px;"));
}

TEST_F(StyleSheetTest, ArgumentsCanChangeTheSheet) {
  loadSheet("a { } b { }");
  EXPECT_THAT(evaluate("nameOfError(() => sheet.insertRule("
                       "    { toString() { sheet.deleteRule(0); return 'c { }'; } }, 2))"),
              Eq("IndexSizeError"));
  EXPECT_THAT(evaluate("(sheet.cssRules[0].style.setProperty('fill', "
                       "    { toString() { s.textContent = ''; return 'red'; } }), texts(sheet))"),
              Eq("b { fill: red; }"));
  EXPECT_THAT(evaluate("texts(s.sheet)"), Eq(""));
}

/// A script that holds any of the objects can reach the others.
TEST_F(StyleSheetTest, ObjectsStayAsLongAsOneIsUsed) {
  loadSheet("");
  const std::string newStyle =
      "(() => { const e = document.createElementNS(ns, 'style');"
      "  e.textContent = \"@import 'a'; b { fill: red }\"; e.mark = 'x';"
      "  document.documentElement.appendChild(e); return e; })()";
  EXPECT_THAT(run("let style = " + newStyle +
                  ".sheet.cssRules[1].style;"
                  "let imported = " +
                  newStyle +
                  ".sheet.cssRules[0].styleSheet;"
                  "let rules = " +
                  newStyle +
                  ".sheet.cssRules;"
                  "for (const e of document.querySelectorAll('style')) e.remove();"),
              Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(evaluate("(style.stroke = 'blue', style.cssText)"), Eq("fill: red; stroke: blue;"));
  EXPECT_THAT(evaluate("imported.ownerRule.parentStyleSheet.cssRules[1].selectorText"), Eq("b"));
  EXPECT_THAT(evaluate("rules[1].parentStyleSheet.cssRules === rules"), Eq("true"));

  EXPECT_THAT(run("style = imported = rules = null;"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(evaluate("document.styleSheets.length"), Eq("0"));
}

TEST_F(StyleSheetTest, SheetKeepsItsElement) {
  loadSheet("");
  EXPECT_THAT(run("s.mark = 'x'; const rule = (s.sheet.insertRule('a { }'), sheet.cssRules[0]);"),
              Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(evaluate("rule.parentStyleSheet.ownerNode.mark"), Eq("x"));
}

TEST_F(StyleSheetTest, UnusedSheetsAreFreed) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 1024 * 1024;
  loadSheet("", std::move(options));
  const std::size_t before = bindings->elementObjectCount();
  EXPECT_THAT(run("const text = '@import \"a\"; b { --x: ' + 'x'.repeat(10000) + ' }';"
                  "for (let i = 0; i < 100; ++i) {"
                  "  const e = document.createElementNS(ns, 'style'); e.textContent = text;"
                  "  document.documentElement.appendChild(e);"
                  "  const {sheet} = e; sheet.cssRules[0].styleSheet.media;"
                  "  sheet.cssRules[1].style.fill = 'red'; sheet.deleteRule(0); e.remove();"
                  "}"),
              Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(bindings->elementObjectCount(), Eq(before + 1));  // The root element.
}

TEST_F(StyleSheetTest, MemoryLimitCountsTheRules) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 1024 * 1024;
  loadSheet("", std::move(options));
  EXPECT_THAT(run("const kept = [], text = 'a { --x: ' + 'x'.repeat(10000) + ' } b';"
                  "for (let i = 0;; ++i) { s.textContent = text + i; kept.push(s.sheet); }"),
              IsError(ScriptErrorType::MemoryLimit));
}

TEST_F(StyleSheetTest, WriteLimitCountsTheWholeSheet) {
  ScriptOptions options = TestOptions();
  options.limits.writtenBytes = 100'000;
  loadSheet("a { --x: " + std::string(10'000, 'x') + " }", std::move(options));
  EXPECT_THAT(run("for (let i = 0; i < 100; ++i) sheet.insertRule('b { }');"),
              IsError(ScriptErrorType::WriteLimit));
}

TEST_F(StyleSheetTest, OtherCodeCanSetTheRules) {
  loadSheet("rect { fill: red }");
  EXPECT_THAT(styleElement().setRules(".c { fill: blue }"), testing::Ne(std::nullopt));
  EXPECT_THAT(evaluate("[s.sheet === sheet, texts(s.sheet), s.textContent]"),
              Eq("false,.c { fill: blue; },rect { fill: red }"));
}

/// A sheet is only another way to see the rules, so scripts that only read must not change them.
TEST_F(StyleSheetTest, ReadingChangesNothing) {
  loadSheet("rect { fill: red } @import 'late'; 1 { }");
  const std::uint64_t version = styleElement().rules().version;
  EXPECT_THAT(run("texts(sheet); document.styleSheets[0].cssRules[0].style.fill;"
                  "sheet.cssRules[0].selectorText = '1'; sheet.cssRules[0].style.fill = '1';"),
              Eq(std::nullopt));
  EXPECT_THAT(styleElement().rules().version, Eq(version));
}

}  // namespace
}  // namespace donner::script
