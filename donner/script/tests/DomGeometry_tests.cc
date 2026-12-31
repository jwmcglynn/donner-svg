#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <utility>

#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

class DomGeometryTest : public DomBindingsTest {};

TEST_F(DomGeometryTest, DomPointAndSvgPointAlias) {
  load(R"(<g id="g"/>)");
  EXPECT_THAT(evaluate("DOMPoint === SVGPoint"), Eq("true"));
  EXPECT_THAT(evaluate("DOMMatrix === SVGMatrix"), Eq("true"));
  EXPECT_THAT(evaluate("(() => { const dp = Object.getOwnPropertyDescriptor(globalThis, "
                       "'DOMPoint'); const sp = Object.getOwnPropertyDescriptor(globalThis, "
                       "'SVGPoint'); return [sp.writable, sp.enumerable, sp.configurable]"
                       ".join(',') === [dp.writable, dp.enumerable, dp.configurable]"
                       ".join(','); })()"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const dm = Object.getOwnPropertyDescriptor(globalThis, "
                       "'DOMMatrix'); const sm = Object.getOwnPropertyDescriptor(globalThis, "
                       "'SVGMatrix'); return [sm.writable, sm.enumerable, sm.configurable]"
                       ".join(',') === [dm.writable, dm.enumerable, dm.configurable]"
                       ".join(','); })()"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const p = new DOMPoint(); "
                       "return [p.x, p.y, p.z, p.w].join(','); })()"),
              Eq("0,0,0,1"));
  EXPECT_THAT(evaluate("(() => { const p = new SVGPoint(2, 3, 4, 5); "
                       "return [p instanceof DOMPoint, p instanceof SVGPoint, "
                       "p.x, p.y, p.z, p.w].join(','); })()"),
              Eq("true,true,2,3,4,5"));
  EXPECT_THAT(evaluate("(() => { const p = SVGPoint.fromPoint({x: 7, y: 8}); "
                       "return [p instanceof DOMPoint, p.x, p.y, p.z, p.w].join(','); })()"),
              Eq("true,7,8,0,1"));
  EXPECT_THAT(evaluate("(() => { const p = new DOMPoint(1, 2).matrixTransform("
                       "{a: 2, d: 3, e: 10, f: 20}); "
                       "return [p.x, p.y, p.z, p.w].join(','); })()"),
              Eq("12,26,0,1"));
}

TEST_F(DomGeometryTest, DomMatrixOperationsAndErrors) {
  load(R"(<g id="g"/>)");
  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const m = new DOMMatrix(); "
                       "return [m.a, m.b, m.c, m.d, m.e, m.f].join(','); })()"),
              Eq("1,0,0,1,0,0"));
  EXPECT_THAT(evaluate("(() => { const m = new DOMMatrix([2, 0, 0, 4, 10, 20]).inverse(); "
                       "return [m instanceof SVGMatrix, m.a, m.b, m.c, m.d, m.e, m.f]"
                       ".join(','); })()"),
              Eq("true,0.5,0,0,0.25,-5,-5"));
  EXPECT_THAT(evaluate("(() => { const m = new DOMMatrix([2, 1, 0, 0, 3, 4, 0, 0, 0, 0, 1, 0, "
                       "5, 6, 0, 1]); return [m.a, m.b, m.c, m.d, m.e, m.f].join(','); })()"),
              Eq("2,1,3,4,5,6"));
  EXPECT_THAT(evaluate("(() => { const m = SVGMatrix.fromMatrix({a: 2, d: 3, e: 4, f: 5}); "
                       "return [m instanceof DOMMatrix, m.a, m.d, m.e, m.f].join(','); })()"),
              Eq("true,2,3,4,5"));
  EXPECT_THAT(evaluate("(() => { const s = new DOMMatrix([0, 0, 0, 0, 1, 2]).inverse(); "
                       "return Number.isNaN(s.a) && Number.isNaN(s.e); })()"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const p = new DOMMatrix([1, 0, 0, 1, 5, 6])"
                       ".multiply(new DOMMatrix([2, 0, 0, 3, 0, 0]))"
                       ".transformPoint({x: 3, y: 4}); return [p.x, p.y].join(','); })()"),
              Eq("11,18"));
  EXPECT_THAT(evaluate("errorName(() => new DOMMatrix([1, 2, 3]))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => new DOMMatrix([1, 0, Symbol(), 0, 0, 1, 0, 0, "
                       "0, 0, 1, 0, 0, 0, 0, 1]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => new DOMMatrix('not-a-seq'))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => DOMPoint.prototype.matrixTransform.call(null))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => DOMMatrix.prototype.inverse.call(null))"), Eq("TypeError"));
}

TEST_F(DomGeometryTest, GraphicsElementCtmAndNonGraphicsExclusion) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg id="root" xmlns="http://www.w3.org/2000/svg"
                 width="200" height="100" viewBox="0 0 100 50">
              <defs>
                <linearGradient id="grad"/>
                <clipPath id="clip"/>
                <mask id="m"/>
              </defs>
              <g id="g" transform="translate(10, 20)">
                <rect id="r" x="0" y="0" width="10" height="10" transform="scale(2)"/>
              </g>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("Object.getPrototypeOf(SVGGraphicsElement.prototype) === "
                       "SVGElement.prototype"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const g = document.getElementById('g'); "
                       "const ctm = g.getCTM(); "
                       "return [g instanceof SVGGraphicsElement, g instanceof SVGElement, "
                       "ctm instanceof DOMMatrix, ctm instanceof SVGMatrix, "
                       "ctm.a, ctm.d, ctm.e, ctm.f].join(','); })()"),
              Eq("true,true,true,true,2,2,20,40"));
  EXPECT_THAT(evaluate("(() => { const r = document.getElementById('r'); "
                       "const sctm = r.getScreenCTM(); "
                       "return [sctm instanceof SVGMatrix, sctm.a, sctm.d, sctm.e, sctm.f]"
                       ".join(','); })()"),
              Eq("true,4,4,20,40"));
  EXPECT_THAT(evaluate("(() => { const d = document.createElementNS('http://www.w3.org/2000/svg', "
                       "'rect'); return [d.getCTM() === null, d.getScreenCTM() === null]"
                       ".join(','); })()"),
              Eq("true,true"));
  EXPECT_THAT(evaluate("['grad', 'clip', 'm'].map(id => {"
                       " const el = document.getElementById(id);"
                       " return [el instanceof SVGGraphicsElement, el instanceof SVGElement, "
                       "typeof el.getCTM, typeof el.getScreenCTM].join(':');"
                       "}).join(',')"),
              Eq("false:true:undefined:undefined,false:true:undefined:undefined,"
                 "false:true:undefined:undefined"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('g').getCTM.call("
                       "document.getElementById('grad')))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("(() => { const RealMatrix = DOMMatrix; DOMMatrix = null; "
                       "const safe = document.getElementById('g').getCTM(); "
                       "return safe instanceof RealMatrix && safe.a === 2; })()"),
              Eq("true"));
}

}  // namespace
}  // namespace donner::script
