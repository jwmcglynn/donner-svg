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

TEST_F(DomGeometryTest, DomRectAndSvgRectAlias) {
  load(R"(<g id="g"/>)");
  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("DOMRect === SVGRect"), Eq("true"));
  EXPECT_THAT(evaluate("(() => { const dr = Object.getOwnPropertyDescriptor(globalThis, "
                       "'DOMRect'); const sr = Object.getOwnPropertyDescriptor(globalThis, "
                       "'SVGRect'); return [sr.writable, sr.enumerable, sr.configurable]"
                       ".join(',') === [dr.writable, dr.enumerable, dr.configurable]"
                       ".join(','); })()"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const r = new DOMRect(); "
                       "return [r.x, r.y, r.width, r.height, r.top, r.right, r.bottom, r.left]"
                       ".join(','); })()"),
              Eq("0,0,0,0,0,0,0,0"));
  EXPECT_THAT(evaluate("(() => { const r = new SVGRect(10, 20, -4, 6); "
                       "return [r instanceof DOMRect, r.top, r.right, r.bottom, r.left]"
                       ".join(','); })()"),
              Eq("true,20,10,26,6"));
  EXPECT_THAT(evaluate("(() => { const r = DOMRect.fromRect({x: 3, y: 4, width: 5, height: 6}); "
                       "r.x = 1; return [r instanceof SVGRect, r.left, r.right].join(','); })()"),
              Eq("true,1,6"));
  EXPECT_THAT(evaluate("errorName(() => DOMRect.fromRect(5))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("(() => { const r = new DOMRect(10, Infinity, NaN, -Infinity); "
                       "return [Number.isNaN(r.left), Number.isNaN(r.right), "
                       "Number.isNaN(r.top), Number.isNaN(r.bottom)].join(','); })()"),
              Eq("true,true,true,true"));
  EXPECT_THAT(evaluate("(() => { const r = { get x() { throw new Error('unused'); }, "
                       "y: 5, height: 3 }; "
                       "return Object.getOwnPropertyDescriptor(DOMRect.prototype, 'top')"
                       ".get.call(r); })()"),
              Eq("5"));
  EXPECT_THAT(evaluate("errorName(() => Object.getOwnPropertyDescriptor(DOMRect.prototype, "
                       "'left').get.call(null))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("(() => { const root = document.documentElement; "
                       "root.setAttribute('viewBox', '2 3 10 20'); "
                       "const bv = root.viewBox.baseVal; "
                       "const edges = [bv instanceof DOMRect, bv instanceof SVGRect, bv.left, "
                       "bv.right, bv.top, bv.bottom]; bv.x = 7; "
                       "return [...edges, root.getAttribute('viewBox')].join(','); })()"),
              Eq("true,true,2,12,3,23,7 3 10 20"));
}

TEST_F(DomGeometryTest, GraphicsElementGetBBoxOptionsAndExclusion) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
              <defs>
                <linearGradient id="grad"/>
                <clipPath id="clip"><rect x="15" y="25" width="10" height="10"/></clipPath>
                <mask id="m"/>
              </defs>
              <g id="empty"/>
              <rect id="r" x="10" y="20" width="30" height="40" stroke="black" stroke-width="4"
                    clip-path="url(#clip)"/>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox(); "
                       "return [b instanceof DOMRect, b instanceof SVGRect, b.x, b.y, b.width, "
                       "b.height].join(','); })()"),
              Eq("true,true,10,20,30,40"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox({stroke: true}); "
                       "return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("8,18,34,44"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox({fill: false, "
                       "stroke: true}); return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("8,18,34,44"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox({clipped: true}); "
                       "return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("15,25,10,10"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('empty').getBBox(); "
                       "return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("0,0,0,0"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox("
                       "{fill: false, stroke: false}); "
                       "return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("0,0,0,0"));
  EXPECT_THAT(evaluate("(() => { const b = document.getElementById('r').getBBox("
                       "{fill: undefined}); "
                       "return [b.x, b.y, b.width, b.height].join(','); })()"),
              Eq("10,20,30,40"));
  EXPECT_THAT(evaluate("['grad', 'clip', 'm'].map(id => typeof document.getElementById(id).getBBox)"
                       ".join(',')"),
              Eq("undefined,undefined,undefined"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('r').getBBox(42))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('r').getBBox.call("
                       "document.getElementById('grad')))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("(() => { const RealRect = DOMRect; DOMRect = null; "
                       "const b = document.getElementById('r').getBBox(); "
                       "return b instanceof RealRect && b.width === 30; })()"),
              Eq("true"));
}

TEST_F(DomGeometryTest, GeometryElementMethodsAndSvgCreatePoint) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg id="root" xmlns="http://www.w3.org/2000/svg" width="100" height="100">
              <g id="g"/>
              <path id="p" d="M 0 0 L 30 40" pathLength="100" fill="none"
                    stroke="black" stroke-width="10"/>
              <path id="empty" d=""/>
              <rect id="r" x="10" y="20" width="30" height="40" stroke="black" stroke-width="4"/>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const g = document.getElementById('g'); "
                       "const p = document.getElementById('p'); "
                       "const root = document.getElementById('root'); "
                       "return [p instanceof SVGGeometryElement, g instanceof SVGGeometryElement, "
                       "root instanceof SVGSVGElement, typeof g.getTotalLength, "
                       "typeof g.getPointAtLength, typeof g.isPointInFill, "
                       "typeof g.isPointInStroke, typeof g.createSVGPoint].join(','); })()"),
              Eq("true,false,true,undefined,undefined,undefined,undefined,undefined"));
  EXPECT_THAT(evaluate("document.getElementById('p').getTotalLength()"), Eq("50"));
  EXPECT_THAT(evaluate("(() => { const pt = document.getElementById('p').getPointAtLength(25); "
                       "return [pt instanceof DOMPoint, pt.x, pt.y].join(','); })()"),
              Eq("true,15,20"));
  EXPECT_THAT(evaluate("(() => { const pt = document.getElementById('p').getPointAtLength(-5); "
                       "return [pt.x, pt.y].join(','); })()"),
              Eq("0,0"));
  EXPECT_THAT(evaluate("(() => { const pt = document.getElementById('p').getPointAtLength(100); "
                       "return [pt.x, pt.y].join(','); })()"),
              Eq("30,40"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').getPointAtLength())"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').getPointAtLength(NaN))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').getPointAtLength(Infinity))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('empty').getPointAtLength(0))"),
              Eq("InvalidStateError"));
  EXPECT_THAT(evaluate("(() => { const r = document.getElementById('r'); "
                       "return [r.isPointInFill({x: 20, y: 30}), r.isPointInFill({x: 0, y: 0}), "
                       "r.isPointInFill({x: NaN, y: 30}), r.isPointInFill(), "
                       "r.isPointInStroke({x: 10, y: 20}), r.isPointInStroke({x: 25, y: 40}), "
                       "r.isPointInStroke({x: 10, y: Infinity}), r.isPointInStroke()].join(','); "
                       "})()"),
              Eq("true,false,false,false,true,false,false,false"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('r').isPointInFill(7))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('r').isPointInStroke(7))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('r').getTotalLength.call("
                       "document.getElementById('g')))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("(() => { const pt = document.getElementById('root').createSVGPoint(); "
                       "return [pt instanceof DOMPoint, pt.x, pt.y, pt.z, pt.w].join(','); })()"),
              Eq("true,0,0,0,1"));
  EXPECT_THAT(evaluate("(() => { const RealPoint = DOMPoint; DOMPoint = null; "
                       "const p1 = document.getElementById('p').getPointAtLength(0); "
                       "const p2 = document.getElementById('root').createSVGPoint(); "
                       "return p1 instanceof RealPoint && p2 instanceof RealPoint; })()"),
              Eq("true"));
  EXPECT_THAT(evaluate("[Object.getPrototypeOf(SVGGeometryElement.prototype) === "
                       "SVGGraphicsElement.prototype, "
                       "Object.getPrototypeOf(SVGSVGElement.prototype) === "
                       "SVGGraphicsElement.prototype, "
                       "typeof document.getElementById('p').createSVGPoint, "
                       "typeof document.getElementById('root').getTotalLength].join(',')"),
              Eq("true,true,undefined,undefined"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('root').createSVGPoint.call("
                       "document.getElementById('g')))"),
              Eq("TypeError"));
}

TEST_F(DomGeometryTest, SvgRectQueriesAndCreateSvgRect) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg id="root" xmlns="http://www.w3.org/2000/svg" width="200" height="200">
              <g id="grp">
                <rect id="inside" x="10" y="10" width="20" height="20" fill="black"/>
              </g>
              <rect id="overlap" x="40" y="10" width="30" height="20" fill="black"/>
              <rect id="outside" x="120" y="120" width="20" height="20" fill="black"/>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const r = document.getElementById('root').createSVGRect(); "
                       "r.x = 5; return [r instanceof DOMRect, r instanceof SVGRect, "
                       "r.x, r.y, r.width, r.height].join(','); })()"),
              Eq("true,true,5,0,0,0"));
  EXPECT_THAT(evaluate("(() => { const root = document.getElementById('root'); "
                       "const box = root.createSVGRect(); "
                       "box.x = 0; box.y = 0; box.width = 50; box.height = 50; "
                       "const hit = root.getIntersectionList(box, null).map(e => e.id).join(','); "
                       "const scoped = root.getIntersectionList(box, "
                       "document.getElementById('grp')).map(e => e.id).join(','); "
                       "const enc = root.getEnclosureList(box, null).map(e => e.id).join(','); "
                       "return [hit, scoped, enc].join('|'); })()"),
              Eq("inside,overlap|inside|inside"));
  EXPECT_THAT(evaluate("(() => { const root = document.getElementById('root'); "
                       "const box = new SVGRect(0, 0, 50, 50); "
                       "return [root.checkIntersection(document.getElementById('overlap'), box), "
                       "root.checkEnclosure(document.getElementById('overlap'), box), "
                       "root.checkEnclosure(document.getElementById('inside'), box), "
                       "root.checkIntersection(document.getElementById('outside'), box)]"
                       ".join(','); })()"),
              Eq("true,false,true,false"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('root').checkIntersection("
                       "null, new SVGRect(0, 0, 10, 10)))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('root').checkEnclosure("
                       "null, new SVGRect(0, 0, 10, 10)))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('root').getIntersectionList("
                       "null, null))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('root').createSVGRect.call("
                       "document.getElementById('grp')))"),
              Eq("TypeError"));
}

TEST_F(DomGeometryTest, PathElementGetAndSetPathData) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
              <path id="p" d="m 10 20 h 10 a 5 5 0 0 1 10 0 z"/>
              <rect id="r" x="0" y="0" width="10" height="10"/>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const p = document.getElementById('p'); "
                       "return [p instanceof SVGPathElement, p instanceof SVGGeometryElement, "
                       "Object.getPrototypeOf(SVGPathElement.prototype) === "
                       "SVGGeometryElement.prototype].join(','); })()"),
              Eq("true,true,true"));
  EXPECT_THAT(evaluate("document.getElementById('p').getPathData()"
                       ".map(s => s.type + ':' + s.values.join(',')).join('|')"),
              Eq("m:10,20|h:10|a:5,5,0,0,1,10,0|Z:"));
  EXPECT_THAT(evaluate("document.getElementById('p').getPathData({normalize: true})"
                       ".map(s => s.type).every(t => 'MLCZ'.includes(t))"),
              Eq("true"));
  EXPECT_THAT(evaluate("(() => { const p = document.getElementById('p'); "
                       "p.setPathData([{type: 'M', values: [0, 0]}, {type: 'L', values: [30, 40]},"
                       " {type: 'Z', values: []}]); "
                       "return [p.getAttribute('d'), p.getTotalLength()].join('|'); })()"),
              Eq("M 0 0 L 30 40 Z|100"));
  EXPECT_THAT(evaluate("(() => { const p = document.getElementById('p'); "
                       "p.setPathData([{type: 'M', values: [0, 0]}, "
                       "{type: 'A', values: [5, 5, 0, -0, 2, 10, 0]}]); "
                       "return p.getAttribute('d'); })()"),
              Eq("M 0 0 A 5 5 0 0 1 10 0"));
  EXPECT_THAT(evaluate("(() => { const p = document.getElementById('p'); "
                       "p.setPathData([]); "
                       "return [p.getAttribute('d'), p.getPathData().length].join('|'); })()"),
              Eq("|0"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').getPathData(42))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData(null))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData([null]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData([{}]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData("
                       "[{type: 'X', values: []}]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData("
                       "[{type: 'L', values: [1]}]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData("
                       "[{type: 'L', values: [1, NaN]}]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData("
                       "[{type: 'L', values: [1, Infinity]}]))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').getPathData.call("
                       "document.getElementById('r')))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.getElementById('p').setPathData.call("
                       "document.getElementById('r'), []))"),
              Eq("TypeError"));
}

}  // namespace
}  // namespace donner::script
