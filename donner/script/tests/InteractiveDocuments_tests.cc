/// @file
/// Draws interactive documents after sending them events, and compares each with a document that
/// has no scripts and shows the expected result.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/Vector2.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"

namespace donner::script {
namespace {

using svg::DonnerController;
using svg::SVGDocument;
using PointerAction = DonnerController::PointerAction;

SVGDocument Load(std::string_view contents) {
  const std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40">)" +
                             std::string(contents) + "</svg>";
  svg::parser::SVGParser::Options options;
  options.scriptLimits.runTime = std::chrono::hours(1);
  options.scriptLimits.loadTime = std::chrono::hours(1);
  ParseWarningSink warnings;
  ParseResult<SVGDocument> result = svg::parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  return std::move(result).result();
}

/// Compares the drawing of a document that has scripts with one that shows the expected result.
void ExpectLooksLike(SVGDocument& document, std::string_view expected, std::string_view label) {
  EXPECT_THAT(document.takeScriptDiagnostics(), testing::IsEmpty());
  SVGDocument reference = Load(expected);
  editor::tests::CompareBitmapToBitmap(svg::RenderDocumentWithActiveBackend(document),
                                       svg::RenderDocumentWithActiveBackend(reference), label,
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(InteractiveDocuments, ChartFromAScript) {
  SVGDocument document = Load(R"(
    <g id="chart" fill="teal"/>
    <script><![CDATA[
      const chart = document.getElementById('chart');
      [10, 30, 20].forEach((value, i) => {
        const bar = document.createElementNS('http://www.w3.org/2000/svg', 'rect');
        for (const [name, v] of Object.entries({x: 5 + i * 20, y: 40 - value, width: 15,
                                                height: value})) {
          bar.setAttribute(name, v);
        }
        chart.appendChild(bar);
      });
      chart.children[1].style.fill = 'orange';
    ]]></script>)");
  ExpectLooksLike(document, R"(
    <rect x="5" y="30" width="15" height="10" fill="teal"/>
    <rect x="25" y="10" width="15" height="30" fill="orange"/>
    <rect x="45" y="20" width="15" height="20" fill="teal"/>)",
                  "chart");
}

TEST(InteractiveDocuments, HighlightBelowThePointer) {
  SVGDocument document = Load(R"svg(
    <circle cx="20" cy="20" r="15" fill="navy"
            onmouseover="this.setAttribute('fill', 'gold')"
            onmouseout="this.setAttribute('fill', 'navy')"/>
    <circle cx="60" cy="20" r="15" fill="navy"
            onmouseover="evt.target.setAttribute('fill', 'gold')"
            onmouseout="evt.target.setAttribute('fill', 'navy')"/>)svg");
  constexpr std::string_view kNone = R"(<circle cx="20" cy="20" r="15" fill="navy"/>
                                        <circle cx="60" cy="20" r="15" fill="navy"/>)";
  DonnerController controller(document);
  ExpectLooksLike(document, kNone, "highlight_none");
  controller.dispatchPointerEvent(PointerAction::Move, Vector2d(20, 20));
  ExpectLooksLike(document, R"(<circle cx="20" cy="20" r="15" fill="gold"/>
                               <circle cx="60" cy="20" r="15" fill="navy"/>)",
                  "highlight_first");
  controller.dispatchPointerEvent(PointerAction::Move, Vector2d(60, 20));
  ExpectLooksLike(document, R"(<circle cx="20" cy="20" r="15" fill="navy"/>
                               <circle cx="60" cy="20" r="15" fill="gold"/>)",
                  "highlight_second");
  controller.dispatchPointerEvent(PointerAction::Leave, Vector2d(100, 100));
  ExpectLooksLike(document, kNone, "highlight_left");
}

TEST(InteractiveDocuments, SwitchWithAStylesheet) {
  SVGDocument document = Load(R"(
    <style>
      #knob { fill: gray } .on #knob { fill: lime; transform: translate(40px, 0) }
    </style>
    <g id="switch"><rect width="80" height="40" fill="black"/>
      <rect id="knob" x="5" y="5" width="30" height="30"/></g>
    <script>
      const element = document.getElementById('switch');
      element.addEventListener('click', () => element.classList.toggle('on'));
    </script>)");
  constexpr std::string_view kOff = R"(<rect width="80" height="40" fill="black"/>
                                       <rect x="5" y="5" width="30" height="30" fill="gray"/>)";
  DonnerController controller(document);
  const auto click = [&] {
    controller.dispatchPointerEvent(PointerAction::Down, Vector2d(70, 20));
    controller.dispatchPointerEvent(PointerAction::Up, Vector2d(70, 20));
  };
  ExpectLooksLike(document, kOff, "switch_off");
  click();
  ExpectLooksLike(document, R"(<rect width="80" height="40" fill="black"/>
                               <rect x="45" y="5" width="30" height="30" fill="lime"/>)",
                  "switch_on");
  click();
  ExpectLooksLike(document, kOff, "switch_off_again");
}

TEST(InteractiveDocuments, DragAnElement) {
  SVGDocument document = Load(R"(
    <rect id="box" width="20" height="20" fill="crimson"/>
    <script>
      const root = document.documentElement, box = document.getElementById('box');
      let start = null;
      box.addEventListener('pointerdown', e => { start = {x: e.clientX, y: e.clientY}; });
      root.addEventListener('pointermove', e => {
        if (start) {
          box.setAttribute('transform',
                           `translate(${e.clientX - start.x} ${e.clientY - start.y})`);
        }
      });
      root.addEventListener('pointerup', () => { start = null; });
    </script>)");
  DonnerController controller(document);
  controller.dispatchPointerEvent(PointerAction::Down, Vector2d(10, 10));
  controller.dispatchPointerEvent(PointerAction::Move, Vector2d(35, 20));
  controller.dispatchPointerEvent(PointerAction::Up, Vector2d(35, 20));
  controller.dispatchPointerEvent(PointerAction::Move, Vector2d(70, 30));
  ExpectLooksLike(document, R"(<rect x="25" y="10" width="20" height="20" fill="crimson"/>)",
                  "drag");
}

TEST(InteractiveDocuments, AnimationOnTheClockOfTheDocument) {
  SVGDocument document = Load(R"(
    <rect id="bar" width="0" height="40" fill="purple"/>
    <script>
      const bar = document.getElementById('bar');
      function draw(time) {
        bar.setAttribute('width', Math.min(time / 100, 60));
        if (time / 100 !== 60) requestAnimationFrame(draw);
      }
      requestAnimationFrame(draw);
    </script>)");
  document.setTime(2.0);
  ExpectLooksLike(document, R"(<rect width="20" height="40" fill="purple"/>)", "animation_2s");
  document.setTime(6.0);
  document.setTime(7.0);
  ExpectLooksLike(document, R"(<rect width="60" height="40" fill="purple"/>)", "animation_end");
}

}  // namespace
}  // namespace donner::script
