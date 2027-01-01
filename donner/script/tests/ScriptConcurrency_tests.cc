#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/script/DomBindings.h"
#include "donner/svg/DomEvent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/parser/SVGParser.h"

using testing::Eq;
using testing::NotNull;

namespace donner::script {
namespace {

constexpr int kRounds = 200;

class ScriptConcurrencyTest : public testing::Test {
protected:
  void SetUp() override {
    ParseWarningSink warnings;
    ParseResult<svg::SVGDocument> result = svg::parser::SVGParser::ParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="a"/><g id="b"/></svg>)", warnings);
    ASSERT_THAT(result, NoParseError());
    document = std::move(result).result();
    document->setThreadingMode(svg::ThreadingMode::ConcurrentDom);

    ScriptOptions options;
    options.limits.runTime = std::chrono::hours(1);
    bindings = DomBindings::Create(*document, options);
    ASSERT_THAT(bindings, NotNull());
  }

  /// Run a script again and again in its own thread, and \p change in this one.
  void runTogether(std::string_view code, const auto& change) {
    std::latch start(2);
    std::thread scripts([&] {
      start.arrive_and_wait();
      for (int i = 0; i < kRounds; ++i) {
        ASSERT_THAT(bindings->engine().run({.code = code}), Eq(std::nullopt));
        if (i % 8 == 0) {
          bindings->collectRemovedElements();
        }
      }
    });
    start.arrive_and_wait();
    for (int i = 0; i < kRounds; ++i) {
      change();
    }
    scripts.join();
  }

  std::optional<svg::SVGDocument> document;
  std::unique_ptr<DomBindings> bindings;
};

/// Both threads insert and remove elements under the same parent.
TEST_F(ScriptConcurrencyTest, BothThreadsChangeTheTree) {
  svg::SVGElement parent = document->getElementById("a").value();
  runTogether(
      "{ const a = document.getElementById('a');"
      "  const g = document.createElementNS(a.namespaceURI, 'g');"
      "  g.appendChild(document.createElementNS(a.namespaceURI, 'rect'));"
      "  a.appendChild(g); g.classList.add('x'); g.remove(); }",
      [&] {
        svg::SVGElement g = svg::SVGGElement::Create(*document);
        ASSERT_TRUE(parent.appendChild(g).has_value());
        g.setAttribute("fill", "red");
        g.remove();
      });

  bindings.reset();
  EXPECT_THAT(parent.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(document->elementCount(), Eq(3u));
}

/// One thread gives the element new text while the script changes the rules of its sheet.
TEST_F(ScriptConcurrencyTest, BothThreadsChangeAStyleSheet) {
  svg::SVGStyleElement style = svg::SVGStyleElement::Create(*document);
  ASSERT_THAT(document->svgElement().appendChild(style), Succeeds());
  runTogether(
      "{ const sheet = document.styleSheets[0];"
      "  sheet.insertRule('b { fill: blue }', sheet.cssRules.length);"
      "  sheet.cssRules[0].style.stroke = 'red'; sheet.cssRules[0].selectorText = 'c';"
      "  sheet.ownerNode?.sheet.cssRules.length; sheet.deleteRule(0); }",
      [&] {
        style.setContents("a { fill: red }");
        style.setDisabled(true);
      });

  style.setContents("a { fill: red }");
  EXPECT_THAT(style.rules().text, Eq("a { fill: red }"));
}

/// One thread takes elements out of trees that the script removes, which decides whether the script
/// may free them.
TEST_F(ScriptConcurrencyTest, CppTakesElementsThatTheScriptRemoves) {
  runTogether(
      "{ const root = document.documentElement;"
      "  document.getElementById('b')?.remove();"
      "  const b = document.createElementNS(root.namespaceURI, 'g');"
      "  b.id = 'b'; b.appendChild(document.createElementNS(b.namespaceURI, 'rect'));"
      "  root.appendChild(b); }",
      [&] {
        const std::optional<svg::SVGElement> b = document->getElementById("b");
        const std::optional<svg::SVGElement> rect = b ? b->firstChild() : std::nullopt;
        if (rect) {
          EXPECT_THAT(rect->tagName().name, Eq("rect"));
        }
      });

  bindings.reset();
  EXPECT_THAT(document->elementCount(), Eq(4u));
}

/// A script reads and writes attribute objects while another thread changes the style.
TEST_F(ScriptConcurrencyTest, ScriptUsesAttributeObjectsWhileTheStyleChanges) {
  ASSERT_THAT(bindings->engine().run(
                  {.code = "const a = document.getElementById('a');"
                           "const create = (name) =>"
                           "    a.appendChild(document.createElementNS(a.namespaceURI, name));"
                           "const [rect, text] = [create('rect'), create('text')];"
                           "text.textContent = 'x'; text.setAttribute('textLength', '50%');"}),
              Eq(std::nullopt));
  svg::SVGElement text = document->getElementById("a")->lastChild().value();
  bool isVertical = false;
  runTogether(
      "{ rect.pathLength.baseVal = rect.pathLength.baseVal + 1;"
      "  rect.width.baseVal.value = rect.width.baseVal.value + 1;"
      "  document.documentElement.viewBox.baseVal.width; text.textLength.baseVal.value;"
      "  text.className.baseVal = 'x'; }",
      [&] {
        isVertical = !isVertical;
        text.setAttribute("writing-mode", isVertical ? "vertical-rl" : "horizontal-tb");
      });
  EXPECT_THAT(text.previousSibling()->getAttribute("width"),
              testing::Optional(Eq(RcString(std::to_string(kRounds)))));
}

/// Both threads send events to listeners of the script, which change the document.
TEST_F(ScriptConcurrencyTest, BothThreadsSendEvents) {
  ASSERT_THAT(
      bindings->engine().run({.code = "var count = 0;"
                                      "document.getElementById('a').addEventListener('x', (e) => {"
                                      "  ++count; e.target.setAttribute('data-count', count); });"
                                      "document.addEventListener('x', () => ++count);"}),
      Eq(std::nullopt));
  svg::SVGElement a = document->getElementById("a").value();
  runTogether("document.getElementById('a').dispatchEvent(new Event('x', {bubbles: true}))", [&] {
    svg::DomEvent event("x", {.bubbles = true});
    EXPECT_TRUE(a.dispatchEvent(event).has_value());
  });
  EXPECT_THAT(bindings->engine().run({.code = "if (count !== 800) throw new Error(count)"}),
              Eq(std::nullopt));
}

/// Both threads move the focus, whose listeners are scripts, and one removes elements that have it.
TEST_F(ScriptConcurrencyTest, BothThreadsMoveTheFocus) {
  ASSERT_THAT(
      bindings->engine().run(
          {.code = "var changes = 0;"
                   "for (const id of ['a', 'b']) {"
                   "  const e = document.getElementById(id); e.setAttribute('tabindex', '0');"
                   "  for (const type of ['focus', 'blur']) e.addEventListener(type, () => {"
                   "    changes += type === 'focus' ? 1 : -1; e.id; }); }"}),
      Eq(std::nullopt));
  svg::SVGElement a = document->getElementById("a").value();
  runTogether("document.getElementById('b').focus(); document.activeElement.blur();", [&] {
    a.focus();
    a.blur();
  });
  document->activeElement().blur();
  EXPECT_THAT(bindings->engine().run({.code = "if (changes !== 0) throw new Error(changes)"}),
              Eq(std::nullopt));

  runTogether("document.getElementById('b').focus();", [&] {
    a.remove();
    EXPECT_TRUE(document->svgElement().appendChild(a).has_value());
    a.focus();
  });
  document->svgElement().focus();
  EXPECT_THAT(document->activeElement(), Eq(document->svgElement()));
}

/// One thread sends events to elements with listeners, and removes them, while the script creates,
/// removes and frees such elements.
TEST_F(ScriptConcurrencyTest, CppRemovesElementsWithListeners) {
  ASSERT_THAT(bindings->engine().run({.code = "var count = 0;"}), Eq(std::nullopt));
  runTogether(
      "{ const root = document.documentElement;"
      "  document.getElementById('b')?.remove();"
      "  const b = document.createElementNS(root.namespaceURI, 'g');"
      "  b.id = 'b'; b.addEventListener('x', (e) => { ++count; e.currentTarget.remove(); });"
      "  root.appendChild(b); b.dispatchEvent(new Event('x')); root.appendChild(b); }",
      [&] {
        if (std::optional<svg::SVGElement> b = document->getElementById("b")) {
          svg::DomEvent event("x");
          EXPECT_TRUE(b->dispatchEvent(event).has_value());
          b->remove();
        }
      });
  bindings.reset();
  EXPECT_THAT(document->elementCount(), testing::AllOf(testing::Ge(2u), testing::Le(3u)));
}

}  // namespace
}  // namespace donner::script
