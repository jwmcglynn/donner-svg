#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/Path.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/parser/ListParser.h"
#include "donner/svg/parser/PathParser.h"
#include "donner/svg/parser/PointsListParser.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/DocumentParityCheck.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace donner::svg::tests {
namespace {

SVGDocument ParseOrFail(std::string_view source) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto result = parser::SVGParser::ParseSVG(source, sink);
  EXPECT_FALSE(result.hasError()) << (result.hasError() ? result.error().reason.str() : "");
  return std::move(result).result();
}

RendererBitmap RenderDocument(SVGDocument& document) {
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

source::SourceView OpenOrFail(std::string_view source) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto result = source::SourceView::Open(source, sink);
  EXPECT_FALSE(result.hasError()) << (result.hasError() ? result.error().reason.str() : "");
  return std::move(result).result();
}

void ExpectParity(source::SourceView& view, std::string_view label) {
  DocumentParityOptions options;
  options.checkNodePositions = false;
  options.checkRevision = false;
  const ParityReport report =
      CompareEditedDocumentToFreshParse(view.document(), 0, view.sourceText(), options);
  EXPECT_TRUE(report.ok()) << label << ":\n" << report;
}

TEST(TypedSetterParityTests, BasicShapeSettersMatchFreshParse) {
  source::SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="120">)"
                 R"(<rect id="r" x="1" y="2" width="10" height="20" rx="3" ry="4"/>)"
                 R"(<circle id="c" cx="10" cy="20" r="5"/>)"
                 R"(<ellipse id="e" cx="10" cy="20" rx="5" ry="7"/>)"
                 R"(<line id="l" x1="1" y1="2" x2="3" y2="4"/>)"
                 R"(<polygon id="pg" points="0,0 10,0 10,10"/>)"
                 R"(<polyline id="pl" points="0,0 5,5 10,0"/>)"
                 R"(</svg>)");
  SVGDocument& doc = view.document();

  auto r = doc.querySelector("#r")->cast<SVGRectElement>();
  r.setX(Lengthd(5, Lengthd::Unit::Px));
  r.setY(Lengthd(6, Lengthd::Unit::Px));
  r.setWidth(Lengthd(30, Lengthd::Unit::Px));
  r.setHeight(Lengthd(40, Lengthd::Unit::Px));
  r.setRx(Lengthd(2, Lengthd::Unit::Px));
  r.setRy(std::nullopt);
  ExpectParity(view, "rect");

  auto c = doc.querySelector("#c")->cast<SVGCircleElement>();
  c.setCx(Lengthd(15, Lengthd::Unit::Px));
  c.setCy(Lengthd(25, Lengthd::Unit::Px));
  c.setR(Lengthd(12, Lengthd::Unit::Px));
  ExpectParity(view, "circle");

  auto e = doc.querySelector("#e")->cast<SVGEllipseElement>();
  e.setCx(Lengthd(20, Lengthd::Unit::Px));
  e.setCy(Lengthd(30, Lengthd::Unit::Px));
  e.setRx(Lengthd(9, Lengthd::Unit::Px));
  e.setRy(std::nullopt);
  ExpectParity(view, "ellipse");

  auto l = doc.querySelector("#l")->cast<SVGLineElement>();
  l.setX1(Lengthd(10, Lengthd::Unit::Px));
  l.setY1(Lengthd(11, Lengthd::Unit::Px));
  l.setX2(Lengthd(50, Lengthd::Unit::Px));
  l.setY2(Lengthd(51, Lengthd::Unit::Px));
  ExpectParity(view, "line");

  auto pg = doc.querySelector("#pg")->cast<SVGPolygonElement>();
  pg.setPoints({Vector2d(1, 2), Vector2d(30, 4), Vector2d(15, 40)});
  ExpectParity(view, "polygon");

  auto pl = doc.querySelector("#pl")->cast<SVGPolylineElement>();
  pl.setPoints({Vector2d(2, 3), Vector2d(20, 25)});
  ExpectParity(view, "polyline");
}

TEST(TypedSetterParityTests, PathSettersAndSplineRoundTrip) {
  source::SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="120">)"
                 R"(<path id="p" d="M 0 0 L 10 10" fill="black"/>)"
                 R"(</svg>)");
  SVGDocument& doc = view.document();

  auto p = doc.querySelector("#p")->cast<SVGPathElement>();
  p.setD("M 5 5 L 25 25 L 5 45 Z");
  p.setPathLength(100.0);
  ExpectParity(view, "path setD+pathLength");

  const Path spline = PathBuilder()
                          .moveTo(Vector2d(10.1234567, 20.7654321))
                          .curveTo(Vector2d(15, 5), Vector2d(25, 35), Vector2d(40, 20))
                          .closePath()
                          .moveTo(Vector2d(50, 50))
                          .lineTo(Vector2d(70, 60))
                          .build();
  p.setSpline(spline);
  ExpectParity(view, "path setSpline multi-subpath");
  EXPECT_EQ(p.d(), spline.toSVGPathData());

  SVGDocument fresh = ParseOrFail(view.sourceText());
  Renderer docRenderer;
  docRenderer.draw(doc);
  Renderer freshRenderer;
  freshRenderer.draw(fresh);
  editor::tests::CompareBitmapToBitmap(docRenderer.takeSnapshot(), freshRenderer.takeSnapshot(),
                                       "path_setspline_pixels",
                                       editor::tests::PixelmatchIdentityParams());

  // Non-finite spline points must be ignored and leave the previous attribute intact.
  const RcString before = p.d();
  const Path bad = PathBuilder()
                       .moveTo(Vector2d(0, 0))
                       .lineTo(Vector2d(std::numeric_limits<double>::quiet_NaN(), 5))
                       .build();
  p.setSpline(bad);
  EXPECT_EQ(p.d(), before);

  // Empty spline clears path data.
  p.setSpline(Path());
  EXPECT_EQ(p.d(), "");
  ExpectParity(view, "path empty setSpline");

  p.setPathLength(std::nullopt);
  ExpectParity(view, "path clear pathLength");
}

TEST(TypedSetterParityTests, PathSetSplineTenThousandPointsBenchmark) {
  SVGDocument doc = ParseOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200"><path id="p"/></svg>)");
  auto p = doc.querySelector("#p")->cast<SVGPathElement>();
  PathBuilder builder;
  builder.moveTo(Vector2d(0.0, 0.0));
  for (int i = 1; i < 10000; ++i) {
    builder.lineTo(Vector2d(i * 0.02, std::sin(i * 0.05) * 20.0 + 100.0));
  }
  const Path path = builder.build();

  const auto start = std::chrono::steady_clock::now();
  p.setSpline(path);
  const auto end = std::chrono::steady_clock::now();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
  std::cout << "[BENCH] setSpline(10000 points): " << ms << " ms, d bytes=" << p.d().size() << "\n";
  EXPECT_FALSE(p.d().empty());
  EXPECT_EQ(p.computedSpline()->points().size(), 10000u);
}

TEST(TypedSetterParityTests, ViewportPaintTextAndFilterSettersMatchFreshParse) {
  source::SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">)"
      R"(<defs>)"
      R"(<linearGradient id="lg"><stop id="st" offset="0.1" stop-color="#ff0000" stop-opacity="0.5"/></linearGradient>)"
      R"(<radialGradient id="rg"/>)"
      R"(<pattern id="pt" width="10" height="10"/>)"
      R"(<marker id="mk" markerWidth="4" markerHeight="4"/>)"
      R"(<clipPath id="cp"/>)"
      R"(<mask id="ms"/>)"
      R"(<symbol id="sy"/>)"
      R"(<view id="vw"/>)"
      R"(<filter id="fl"><feOffset id="fo" dx="1" dy="2"/><feGaussianBlur id="fg" stdDeviation="2"/>)"
      R"(<feBlend id="fb" mode="normal"/><feComposite id="fc" operator="over"/></filter>)"
      R"(<path id="tp_path" d="M 0 20 L 80 20"/>)"
      R"(</defs>)"
      R"(<style id="style_el">rect { fill: red; }</style>)"
      R"(<use id="u" href="#sy"/>)"
      R"(<image id="im" width="10" height="10"/>)"
      R"(<foreignObject id="fo_el" width="20" height="20"/>)"
      R"(<a id="a_el" href="#top" target="_blank"><text id="tx" x="1" y="2"><textPath id="tp" href="#tp_path">hi</textPath></text></a>)"
      R"(<mpath id="mp" href="#tp_path"/>)"
      R"(<rect id="box" width="10" height="10"/>)"
      R"(</svg>)");
  SVGDocument& doc = view.document();

  auto root = doc.svgElement();
  root.setViewBox(Box2d::FromXYWH(10, 20, 80, 60));
  root.setPreserveAspectRatio(PreserveAspectRatio{PreserveAspectRatio::Align::XMinYMin,
                                                  PreserveAspectRatio::MeetOrSlice::Slice});
  root.setX(Lengthd(1, Lengthd::Unit::Px));
  root.setY(Lengthd(2, Lengthd::Unit::Px));
  root.setWidth(Lengthd(200, Lengthd::Unit::Px));
  root.setHeight(Lengthd(150, Lengthd::Unit::Px));

  auto lg = doc.querySelector("#lg")->cast<SVGLinearGradientElement>();
  lg.setX1(Lengthd(0.1, Lengthd::Unit::None));
  lg.setY1(Lengthd(0.2, Lengthd::Unit::None));
  lg.setX2(Lengthd(0.9, Lengthd::Unit::None));
  lg.setY2(Lengthd(0.8, Lengthd::Unit::None));
  lg.setGradientUnits(GradientUnits::UserSpaceOnUse);
  lg.setSpreadMethod(GradientSpreadMethod::Reflect);
  lg.setGradientTransform(Transform2d::Translate(5, 6));

  auto rg = doc.querySelector("#rg")->cast<SVGRadialGradientElement>();
  rg.setCx(Lengthd(0.5, Lengthd::Unit::None));
  rg.setCy(Lengthd(0.5, Lengthd::Unit::None));
  rg.setR(Lengthd(0.4, Lengthd::Unit::None));
  rg.setFx(Lengthd(0.2, Lengthd::Unit::None));
  rg.setFy(Lengthd(0.3, Lengthd::Unit::None));
  rg.setFr(Lengthd(0.1, Lengthd::Unit::None));

  auto st = doc.querySelector("#st")->cast<SVGStopElement>();
  st.setOffset(0.75f);
  st.setStopColor(css::Color(css::RGBA(0x11, 0x22, 0x33, 0xFF)));
  st.setStopOpacity(0.8);

  auto pt = doc.querySelector("#pt")->cast<SVGPatternElement>();
  pt.setPatternUnits(PatternUnits::UserSpaceOnUse);
  pt.setPatternContentUnits(PatternContentUnits::ObjectBoundingBox);
  pt.setViewBox(Box2d::FromXYWH(0, 0, 10, 10));
  pt.setPatternTransform(Transform2d::Scale(2, 3));
  pt.setHref(std::nullopt);

  auto mk = doc.querySelector("#mk")->cast<SVGMarkerElement>();
  mk.setMarkerWidth(Lengthd(8, Lengthd::Unit::None));
  mk.setMarkerHeight(Lengthd(6, Lengthd::Unit::None));
  mk.setRefX(Lengthd(2, Lengthd::Unit::None));
  mk.setRefY(Lengthd(3, Lengthd::Unit::None));
  mk.setMarkerUnits(MarkerUnits::UserSpaceOnUse);
  mk.setOrient(MarkerOrient::AutoStartReverse());

  auto cp = doc.querySelector("#cp")->cast<SVGClipPathElement>();
  cp.setClipPathUnits(ClipPathUnits::ObjectBoundingBox);

  auto ms = doc.querySelector("#ms")->cast<SVGMaskElement>();
  ms.setMaskUnits(MaskUnits::UserSpaceOnUse);
  ms.setMaskContentUnits(MaskContentUnits::ObjectBoundingBox);
  ms.setX(Lengthd(1, Lengthd::Unit::None));
  ms.setY(Lengthd(2, Lengthd::Unit::None));
  ms.setWidth(Lengthd(30, Lengthd::Unit::None));
  ms.setHeight(Lengthd(40, Lengthd::Unit::None));

  auto sy = doc.querySelector("#sy")->cast<SVGSymbolElement>();
  sy.setViewBox(Box2d::FromXYWH(0, 0, 20, 20));
  sy.setRefX(Lengthd(3, Lengthd::Unit::None));
  sy.setRefY(Lengthd(4, Lengthd::Unit::None));

  auto vw = doc.querySelector("#vw")->cast<SVGViewElement>();
  vw.setViewBox(Box2d::FromXYWH(5, 5, 50, 50));
  vw.setPreserveAspectRatio(PreserveAspectRatio::None());

  auto u = doc.querySelector("#u")->cast<SVGUseElement>();
  u.setHref("#mk");
  u.setX(Lengthd(5, Lengthd::Unit::Px));
  u.setY(Lengthd(6, Lengthd::Unit::Px));
  u.setWidth(Lengthd(12, Lengthd::Unit::Px));
  u.setHeight(Lengthd(14, Lengthd::Unit::Px));

  auto im = doc.querySelector("#im")->cast<SVGImageElement>();
  im.setHref("img.png");
  im.setX(Lengthd(3, Lengthd::Unit::Px));
  im.setY(Lengthd(4, Lengthd::Unit::Px));

  auto foEl = doc.querySelector("#fo_el")->cast<SVGForeignObjectElement>();
  foEl.setWidth(Lengthd(50, Lengthd::Unit::Px));
  foEl.setHeight(Lengthd(60, Lengthd::Unit::Px));

  auto styleEl = doc.querySelector("#style_el")->cast<SVGStyleElement>();
  styleEl.setMedia("screen");
  styleEl.setTitle("main");

  auto tx = doc.querySelector("#tx")->cast<SVGTextElement>();
  tx.setTextLength(Lengthd(60, Lengthd::Unit::Px));
  tx.setLengthAdjust(LengthAdjust::SpacingAndGlyphs);
  tx.setXList({Lengthd(5, Lengthd::Unit::Px), Lengthd(15, Lengthd::Unit::Px)});
  tx.setRotateList({10.0, 20.0});

  auto tp = doc.querySelector("#tp")->cast<SVGTextPathElement>();
  tp.setStartOffset(Lengthd(10, Lengthd::Unit::Percent));
  tp.setMethod(TextPathMethod::Stretch);
  tp.setSpacing(TextPathSpacing::Auto);
  tp.setSide(TextPathSide::Right);

  auto aEl = doc.querySelector("#a_el")->cast<SVGAElement>();
  aEl.setHref("#bottom");
  aEl.setTarget("_self");

  auto mp = doc.querySelector("#mp")->cast<SVGMPathElement>();
  mp.setHref("#tp_path");

  auto fl = doc.querySelector("#fl")->cast<SVGFilterElement>();
  fl.setFilterUnits(FilterUnits::UserSpaceOnUse);
  fl.setPrimitiveUnits(PrimitiveUnits::ObjectBoundingBox);
  fl.setX(Lengthd(0, Lengthd::Unit::Px));
  fl.setY(Lengthd(0, Lengthd::Unit::Px));
  fl.setWidth(Lengthd(80, Lengthd::Unit::Px));
  fl.setHeight(Lengthd(80, Lengthd::Unit::Px));

  auto fo = doc.querySelector("#fo")->cast<SVGFEOffsetElement>();
  fo.setOffset(3.0, 4.0);
  fo.setResult("off");

  auto fg = doc.querySelector("#fg")->cast<SVGFEGaussianBlurElement>();
  fg.setStdDeviation(1.5, 2.5);
  fg.setEdgeMode(FilterEdgeMode::Wrap);

  auto fb = doc.querySelector("#fb")->cast<SVGFEBlendElement>();
  fb.setMode(MixBlendMode::Multiply);

  auto fc = doc.querySelector("#fc")->cast<SVGFECompositeElement>();
  fc.setCompositeOperator(CompositeOperator::Arithmetic);
  fc.setK1(0.1);
  fc.setK2(0.2);

  auto box = doc.querySelector("#box")->cast<SVGGraphicsElement>();
  box.setClassName("cls");
  box.setStyle("fill: blue;");
  box.updateStyle("stroke: green;");
  box.setTransform(Transform2d::Translate(7, 8));
  ASSERT_THAT(box.setRequiredExtensions(std::vector<RcString>{"ext1"}), Succeeds());
  ASSERT_THAT(box.setSystemLanguage(std::vector<RcString>{"en", "fr"}), Succeeds());
  box.setId("box2");

  ExpectParity(view, "all element families");

  // Verify clearing SVGAElement href clears xlink:href as well.
  source::SourceView xlinkView = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)"
      R"(<a id="a" xlink:href="#old"/>)"
      R"(</svg>)");
  auto xlinkA = xlinkView.document().querySelector("#a")->cast<SVGAElement>();
  xlinkA.setHref(std::nullopt);
  EXPECT_FALSE(xlinkA.hasAttribute(xml::XMLQualifiedNameRef("href")));
  EXPECT_FALSE(xlinkA.hasAttribute(xml::XMLQualifiedNameRef("xlink", "href")));
  ExpectParity(xlinkView, "a clear xlink:href");
}

TEST(TypedSetterParityTests, Issue3679TextPathRefreshesAfterPathLengthSetter) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="160" height="80">)"
      R"(<defs><path id="p" d="M 10 50 L 150 50" pathLength="100"/></defs>)"
      R"(<text font-size="20" fill="black"><textPath href="#p" startOffset="50%">A</textPath></text>)"
      R"(</svg>)";

  source::SourceView editedView = OpenOrFail(kSvg);
  SVGDocument& edited = editedView.document();
  Renderer renderer;
  renderer.draw(edited);

  auto p = edited.querySelector("#p")->cast<SVGPathElement>();
  p.setPathLength(200.0);
  ExpectParity(editedView, "issue 3679 pathLength");

  SVGDocument fresh = ParseOrFail(editedView.sourceText());
  Renderer editedRenderer;
  editedRenderer.draw(edited);
  Renderer freshRenderer;
  freshRenderer.draw(fresh);
  editor::tests::CompareBitmapToBitmap(editedRenderer.takeSnapshot(), freshRenderer.takeSnapshot(),
                                       "issue_3679_pixels",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TypedSetterParityTests, SetHrefNulloptClearsHrefAndXlinkHref) {
  auto expectCleared = [](source::SourceView& view, SVGElement& element, std::string_view label,
                          bool hasHref) {
    EXPECT_FALSE(hasHref) << label;
    EXPECT_FALSE(element.hasAttribute(xml::XMLQualifiedNameRef("href"))) << label;
    EXPECT_FALSE(element.hasAttribute(xml::XMLQualifiedNameRef("xlink", "href"))) << label;
    const std::string source(view.sourceText());
    EXPECT_EQ(source.find("xlink:href"), std::string::npos) << label << ": " << source;
    EXPECT_EQ(source.find(" href="), std::string::npos) << label << ": " << source;
    ExpectParity(view, label);
  };

  SVGDocument expectedRedDoc = ParseOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><rect width="20" height="20" fill="red"/></svg>)");
  const RendererBitmap expectedRed = RenderDocument(expectedRedDoc);
  SVGDocument expectedEmptyGradDoc = ParseOrFail(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><defs><linearGradient id="g"/></defs><rect width="20" height="20" fill="url(#g)"/></svg>)svg");
  const RendererBitmap expectedEmptyGrad = RenderDocument(expectedEmptyGradDoc);
  SVGDocument expectedEmptyPatDoc = ParseOrFail(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><defs><pattern id="p"/></defs><rect width="20" height="20" fill="url(#p)"/></svg>)svg");
  const RendererBitmap expectedEmptyPat = RenderDocument(expectedEmptyPatDoc);

  struct AttrCase {
    std::string_view attrs;
    std::string_view tag;
  };
  for (const AttrCase& c : {AttrCase{R"(xlink:href="#tmpl")", "xlink"},
                            AttrCase{R"(href="#tmpl" xlink:href="#tmpl")", "both"}}) {
    const std::string_view attrs = c.attrs;
    // Gradient: template provides the red stop.
    {
      const std::string svg =
          R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" )"
          R"(width="20" height="20"><defs><linearGradient id="tmpl">)"
          R"(<stop offset="0" stop-color="red"/></linearGradient><linearGradient id="g" )" +
          std::string(attrs) +
          R"svg(/></defs><rect width="20" height="20" fill="url(#g)"/></svg>)svg";
      source::SourceView view = OpenOrFail(svg);
      SVGDocument& doc = view.document();
      editor::tests::CompareBitmapToBitmap(RenderDocument(doc), expectedRed,
                                           "set_href_nullopt_gradient_before_" + std::string(c.tag),
                                           editor::tests::PixelmatchIdentityParams());

      auto grad = doc.querySelector("#g")->cast<SVGGradientElement>();
      grad.setHref(std::nullopt);
      expectCleared(view, grad, "gradient", grad.href().has_value());
      editor::tests::CompareBitmapToBitmap(RenderDocument(doc), expectedEmptyGrad,
                                           "set_href_nullopt_gradient_after_" + std::string(c.tag),
                                           editor::tests::PixelmatchIdentityParams());
    }

    // Pattern: template provides the red tile.
    {
      const std::string svg =
          R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" )"
          R"(width="20" height="20"><defs><pattern id="tmpl" width="10" height="10" )"
          R"(patternUnits="userSpaceOnUse"><rect width="10" height="10" fill="red"/></pattern>)"
          R"(<pattern id="p" )" +
          std::string(attrs) +
          R"svg(/></defs><rect width="20" height="20" fill="url(#p)"/></svg>)svg";
      source::SourceView view = OpenOrFail(svg);
      SVGDocument& doc = view.document();
      editor::tests::CompareBitmapToBitmap(RenderDocument(doc), expectedRed,
                                           "set_href_nullopt_pattern_before_" + std::string(c.tag),
                                           editor::tests::PixelmatchIdentityParams());

      auto pat = doc.querySelector("#p")->cast<SVGPatternElement>();
      pat.setHref(std::nullopt);
      expectCleared(view, pat, "pattern", pat.href().has_value());
      editor::tests::CompareBitmapToBitmap(RenderDocument(doc), expectedEmptyPat,
                                           "set_href_nullopt_pattern_after_" + std::string(c.tag),
                                           editor::tests::PixelmatchIdentityParams());
    }

    // Filter: template provides the inherited href reference.
    {
      const std::string svg =
          R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" )"
          R"(width="20" height="20"><defs><filter id="tmpl" x="0%" y="0%" width="100%" height="100%">)"
          R"(<feFlood flood-color="red"/></filter><filter id="f" )" +
          std::string(attrs) +
          R"svg(/></defs><rect width="20" height="20" fill="blue" filter="url(#f)"/></svg>)svg";
      source::SourceView view = OpenOrFail(svg);
      SVGDocument& doc = view.document();
      auto fl = doc.querySelector("#f")->cast<SVGFilterElement>();
      ASSERT_EQ(fl.href(), "#tmpl") << attrs;
      fl.setHref(std::nullopt);
      expectCleared(view, fl, "filter", fl.href().has_value());
    }

    // MPath: setHref(std::nullopt) removes only `href`, leaving `xlink:href` fallback active.
    {
      const std::string svg =
          R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)"
          R"(<defs><path id="tmpl" d="M 0 0 L 10 10"/></defs>)"
          R"(<mpath id="mp" )" +
          std::string(attrs) + R"(/></svg>)";
      source::SourceView view = OpenOrFail(svg);
      SVGDocument& doc = view.document();
      auto mp = doc.querySelector("#mp")->cast<SVGMPathElement>();
      ASSERT_EQ(mp.href(), "#tmpl") << attrs;
      mp.setHref(std::nullopt);
      EXPECT_FALSE(mp.hasAttribute(xml::XMLQualifiedNameRef("href"))) << attrs;
      const std::string_view attrText(attrs);
      if (attrText.find("xlink:href") != std::string_view::npos) {
        EXPECT_TRUE(mp.hasAttribute(xml::XMLQualifiedNameRef("xlink", "href"))) << attrs;
        EXPECT_EQ(mp.href(), "#tmpl") << attrs;
      } else {
        EXPECT_THAT(mp.href(), testing::Eq(std::nullopt)) << attrs;
      }
      ExpectParity(view, "mpath");
    }
  }
}

TEST(TypedSetterParityTests, SetHrefNulloptMatchesXLinkByNamespaceUri) {
  auto verifyClearedCustomPrefix = [](source::SourceView& view, SVGElement& element,
                                      std::string_view label, bool hasHref) {
    EXPECT_FALSE(hasHref) << label;
    EXPECT_FALSE(element.hasAttribute(xml::XMLQualifiedNameRef("href"))) << label;
    EXPECT_FALSE(element.hasAttribute(xml::XMLQualifiedNameRef("xl", "href"))) << label;
    EXPECT_TRUE(element.hasAttribute(xml::XMLQualifiedNameRef("xlink", "href"))) << label;
    EXPECT_EQ(element.getAttribute(xml::XMLQualifiedNameRef("xlink", "href")),
              std::optional<RcString>("#other"))
        << label;
    ExpectParity(view, label);
  };

  constexpr std::string_view kNsDecls =
      R"(xmlns="http://www.w3.org/2000/svg" xmlns:xl="http://www.w3.org/1999/xlink" )"
      R"(xmlns:xlink="https://example.com/not-xlink")";

  // Linear gradient.
  {
    source::SourceView view = OpenOrFail(
        "<svg " + std::string(kNsDecls) +
        R"(><defs><linearGradient id="tmpl"/><linearGradient id="g" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></defs></svg>)");
    auto grad = view.document().querySelector("#g")->cast<SVGGradientElement>();
    grad.setHref(std::nullopt);
    verifyClearedCustomPrefix(view, grad, "linearGradient-xl", grad.href().has_value());
  }

  // Radial gradient.
  {
    source::SourceView view = OpenOrFail(
        "<svg " + std::string(kNsDecls) +
        R"(><defs><radialGradient id="tmpl"/><radialGradient id="g" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></defs></svg>)");
    auto grad = view.document().querySelector("#g")->cast<SVGGradientElement>();
    grad.setHref(std::nullopt);
    verifyClearedCustomPrefix(view, grad, "radialGradient-xl", grad.href().has_value());
  }

  // Pattern.
  {
    source::SourceView view = OpenOrFail(
        "<svg " + std::string(kNsDecls) +
        R"(><defs><pattern id="tmpl"/><pattern id="p" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></defs></svg>)");
    auto pat = view.document().querySelector("#p")->cast<SVGPatternElement>();
    pat.setHref(std::nullopt);
    verifyClearedCustomPrefix(view, pat, "pattern-xl", pat.href().has_value());
  }

  // Filter.
  {
    source::SourceView view = OpenOrFail(
        "<svg " + std::string(kNsDecls) +
        R"(><defs><filter id="tmpl"/><filter id="f" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></defs></svg>)");
    auto fl = view.document().querySelector("#f")->cast<SVGFilterElement>();
    fl.setHref(std::nullopt);
    verifyClearedCustomPrefix(view, fl, "filter-xl", fl.href().has_value());
  }

  // Anchor element.
  {
    source::SourceView view =
        OpenOrFail("<svg " + std::string(kNsDecls) +
                   R"(><a id="a" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></svg>)");
    auto anchor = view.document().querySelector("#a")->cast<SVGAElement>();
    anchor.setHref(std::nullopt);
    verifyClearedCustomPrefix(view, anchor, "a-xl", anchor.href().has_value());
  }

  // MPath removes only `href`, leaving custom-prefix XLink `xl:href` fallback active.
  {
    source::SourceView view = OpenOrFail(
        "<svg " + std::string(kNsDecls) +
        R"(><defs><path id="tmpl" d="M 0 0 L 10 10"/></defs><mpath id="mp" href="#tmpl" xl:href="#tmpl" xlink:href="#other"/></svg>)");
    auto mp = view.document().querySelector("#mp")->cast<SVGMPathElement>();
    ASSERT_EQ(mp.href(), "#tmpl");
    mp.setHref(std::nullopt);
    EXPECT_FALSE(mp.hasAttribute(xml::XMLQualifiedNameRef("href")));
    EXPECT_TRUE(mp.hasAttribute(xml::XMLQualifiedNameRef("xl", "href")));
    EXPECT_TRUE(mp.hasAttribute(xml::XMLQualifiedNameRef("xlink", "href")));
    EXPECT_EQ(mp.href(), "#tmpl");
    ExpectParity(view, "mpath-xl");
  }
}

TEST(TypedSetterParityTests, RemoveHrefFallsBackToCustomXLinkPrefix) {
  constexpr std::string_view kNsDecls =
      R"(xmlns="http://www.w3.org/2000/svg" xmlns:xl="http://www.w3.org/1999/xlink" xmlns:xlink="http://www.w3.org/1999/xlink")";
  const auto removeAndCheck = [&](std::string_view label, const std::string& markup, auto getHref) {
    for (const std::string_view prefix : {"xl", "xlink"}) {
      SCOPED_TRACE(std::string(label) + "-" + std::string(prefix));
      std::string expanded = markup;
      const std::string placeholder = "PREFIX:";
      for (std::size_t pos = expanded.find(placeholder); pos != std::string::npos;
           pos = expanded.find(placeholder, pos)) {
        expanded.replace(pos, placeholder.size(), std::string(prefix) + ":");
      }
      source::SourceView view =
          OpenOrFail("<svg " + std::string(kNsDecls) + ">" + expanded + "</svg>");
      auto element = view.document().querySelector("#t").value();
      element.removeAttribute("href");
      EXPECT_EQ(getHref(element), "#two") << label << "-" << prefix;
      ExpectParity(view, std::string(label) + "-" + std::string(prefix));
    }
  };

  removeAndCheck(
      "linearGradient",
      R"(<defs><linearGradient id="one"/><linearGradient id="two"/><linearGradient id="t" href="#one" PREFIX:href="#two"/></defs>)",
      [](SVGElement el) { return el.cast<SVGGradientElement>().href().value_or(RcString()); });
  removeAndCheck(
      "radialGradient",
      R"(<defs><radialGradient id="one"/><radialGradient id="two"/><radialGradient id="t" href="#one" PREFIX:href="#two"/></defs>)",
      [](SVGElement el) { return el.cast<SVGGradientElement>().href().value_or(RcString()); });
  removeAndCheck(
      "pattern",
      R"(<defs><pattern id="one"/><pattern id="two"/><pattern id="t" href="#one" PREFIX:href="#two"/></defs>)",
      [](SVGElement el) { return el.cast<SVGPatternElement>().href().value_or(RcString()); });
  removeAndCheck(
      "filter",
      R"(<defs><filter id="one"/><filter id="two"/><filter id="t" href="#one" PREFIX:href="#two"/></defs>)",
      [](SVGElement el) { return el.cast<SVGFilterElement>().href().value_or(RcString()); });
  removeAndCheck("image", R"(<image id="t" href="#one" PREFIX:href="#two"/>)",
                 [](SVGElement el) { return el.cast<SVGImageElement>().href(); });
  removeAndCheck(
      "feImage",
      R"(<defs><filter><feImage id="t" href="#one" PREFIX:href="#two"/></filter></defs>)",
      [](SVGElement el) { return el.cast<SVGFEImageElement>().href(); });
  removeAndCheck("a", R"(<a id="t" href="#one" PREFIX:href="#two"/>)",
                 [](SVGElement el) { return el.cast<SVGAElement>().href().value_or(RcString()); });
  removeAndCheck(
      "textPath",
      R"(<defs><path id="one" d="M0 0L1 1"/><path id="two" d="M0 0L2 2"/></defs><text><textPath id="t" href="#one" PREFIX:href="#two">hi</textPath></text>)",
      [](SVGElement el) { return el.cast<SVGTextPathElement>().href().value_or(RcString()); });
  removeAndCheck(
      "use",
      R"(<defs><rect id="one" width="2" height="2"/><rect id="two" width="4" height="4"/></defs><use id="t" href="#one" PREFIX:href="#two"/>)",
      [](SVGElement el) { return el.cast<SVGUseElement>().href(); });
}

TEST(TypedSetterParityTests, ListAndPathSettersRejectOverLimitWithoutModifying) {
  // Polygon and Polyline: PointsListParser::kMaximumPoints.
  {
    SVGDocument doc =
        ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><polygon id="pg" points="1,2 3,4"/>)"
                    R"(<polyline id="pl" points="5,6 7,8"/></svg>)");
    std::vector<Vector2d> atLimit;
    atLimit.reserve(parser::PointsListParser::kMaximumPoints);
    for (std::size_t i = 0; i < parser::PointsListParser::kMaximumPoints; ++i) {
      atLimit.emplace_back(static_cast<double>(i % 100), static_cast<double>(i / 100));
    }
    std::vector<Vector2d> overLimit = atLimit;
    overLimit[0] = Vector2d(999.0, 999.0);
    overLimit.emplace_back(1.0, 2.0);

    auto pg = doc.querySelector("#pg")->cast<SVGPolygonElement>();
    pg.setPoints(atLimit);
    EXPECT_EQ(pg.points().size(), parser::PointsListParser::kMaximumPoints);
    const Vector2d pgFirstBefore = pg.points().front();
    pg.setPoints(overLimit);
    EXPECT_EQ(pg.points().size(), parser::PointsListParser::kMaximumPoints);
    EXPECT_EQ(pg.points().front(), pgFirstBefore);

    auto pl = doc.querySelector("#pl")->cast<SVGPolylineElement>();
    pl.setPoints(atLimit);
    EXPECT_EQ(pl.points().size(), parser::PointsListParser::kMaximumPoints);
    const Vector2d plFirstBefore = pl.points().front();
    pl.setPoints(overLimit);
    EXPECT_EQ(pl.points().size(), parser::PointsListParser::kMaximumPoints);
    EXPECT_EQ(pl.points().front(), plFirstBefore);
  }

  // Text positioning lists: ListParser::kMaximumItems.
  {
    SVGDocument doc = ParseOrFail(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="tx" x="1" rotate="5">hi</text></svg>)");
    auto tx = doc.querySelector("#tx")->cast<SVGTextElement>();

    SmallVector<Lengthd, 1> lengthsAtLimit;
    SmallVector<double, 1> rotatesAtLimit;
    for (std::size_t i = 0; i < parser::ListParser::kMaximumItems; ++i) {
      lengthsAtLimit.push_back(Lengthd(static_cast<double>(i % 50), Lengthd::Unit::Px));
      rotatesAtLimit.push_back(static_cast<double>(i % 360));
    }
    SmallVector<Lengthd, 1> lengthsOverLimit = lengthsAtLimit;
    lengthsOverLimit[0] = Lengthd(999.0, Lengthd::Unit::Px);
    lengthsOverLimit.push_back(Lengthd(9.0, Lengthd::Unit::Px));
    SmallVector<double, 1> rotatesOverLimit = rotatesAtLimit;
    rotatesOverLimit[0] = 777.0;
    rotatesOverLimit.push_back(9.0);

    tx.setXList(SmallVector<Lengthd, 1>(lengthsAtLimit));
    EXPECT_EQ(tx.xList().size(), parser::ListParser::kMaximumItems);
    const Lengthd xFirstBefore = tx.xList().front();
    tx.setXList(std::move(lengthsOverLimit));
    EXPECT_EQ(tx.xList().size(), parser::ListParser::kMaximumItems);
    EXPECT_EQ(tx.xList().front(), xFirstBefore);

    tx.setRotateList(SmallVector<double, 1>(rotatesAtLimit));
    EXPECT_EQ(tx.rotateList().size(), parser::ListParser::kMaximumItems);
    const double rotateFirstBefore = tx.rotateList().front();
    tx.setRotateList(std::move(rotatesOverLimit));
    EXPECT_EQ(tx.rotateList().size(), parser::ListParser::kMaximumItems);
    EXPECT_DOUBLE_EQ(tx.rotateList().front(), rotateFirstBefore);
  }

  // Path::setSpline: PathParser::kMaximumCommands and kMaximumPoints.
  {
    SVGDocument doc = ParseOrFail(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><path id="p" d="M 1 2 L 3 4"/></svg>)");
    auto p = doc.querySelector("#p")->cast<SVGPathElement>();
    const RcString initialD = p.d();

    PathBuilder tooManyCommands;
    tooManyCommands.moveTo(Vector2d(0.0, 0.0));
    for (std::size_t i = 0; i < parser::PathParser::kMaximumCommands; ++i) {
      tooManyCommands.lineTo(Vector2d(static_cast<double>(i % 10), 1.0));
    }
    p.setSpline(tooManyCommands.build());
    EXPECT_EQ(p.d(), initialD);

    PathBuilder tooManyPoints;
    tooManyPoints.moveTo(Vector2d(0.0, 0.0));
    const std::size_t curvesNeeded = (parser::PathParser::kMaximumPoints / 3u) + 1u;
    for (std::size_t i = 0; i < curvesNeeded; ++i) {
      tooManyPoints.curveTo(Vector2d(1.0, 2.0), Vector2d(3.0, 4.0), Vector2d(5.0, 6.0));
    }
    p.setSpline(tooManyPoints.build());
    EXPECT_EQ(p.d(), initialD);
  }
}

TEST(TypedSetterParityTests, NumericSettersRejectNonFiniteValuesWithoutModifying) {
  const double kNaN = std::numeric_limits<double>::quiet_NaN();
  const double kInf = std::numeric_limits<double>::infinity();

  SVGDocument doc = ParseOrFail(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)svg"
      R"svg(<defs>)svg"
      R"svg(<linearGradient id="lg" gradientTransform="translate(2 3)">)svg"
      R"svg(<stop id="st" offset="0.25" stop-color="red" stop-opacity="0.5"/>)svg"
      R"svg(</linearGradient>)svg"
      R"svg(<pattern id="pt" patternTransform="scale(2 3)"/>)svg"
      R"svg(<marker id="mk" orient="30"/>)svg"
      R"svg(<filter id="fl"><feOffset id="fo" x="10%" y="10%" width="80%" height="80%"/></filter>)svg"
      R"svg(</defs>)svg"
      R"svg(<circle id="c" cx="10" cy="20" r="15"/>)svg"
      R"svg(<polygon id="pg" points="0,0 10,0 10,10"/>)svg"
      R"svg(<text id="tx" x="1 2 3" rotate="10 20 30">abc</text>)svg"
      R"svg(<g id="grp" transform="translate(4 5)"/>)svg"
      R"svg(<path id="p" d="M 0 0 L 10 10"/>)svg"
      R"svg(</svg>)svg");

  auto root = doc.svgElement();
  const std::optional<Box2d> beforeViewBox = root.viewBox();
  root.setViewBox(Box2d::FromXYWH(0, 0, kNaN, 100));
  EXPECT_EQ(root.viewBox(), beforeViewBox);
  root.setViewBox(Box2d::FromXYWH(0, 0, kInf, 100));
  EXPECT_EQ(root.viewBox(), beforeViewBox);
  root.setViewBox(Box2d(Vector2d(-1e308, 0.0), Vector2d(1e308, 100.0)));
  EXPECT_EQ(root.viewBox(), beforeViewBox);

  auto fo = doc.querySelector("#fo")->cast<SVGFEOffsetElement>();
  const Lengthd beforeFoX = fo.x();
  fo.setX(Lengthd(kNaN, Lengthd::Unit::Percent));
  EXPECT_EQ(fo.x(), beforeFoX);
  fo.setX(Lengthd(kInf, Lengthd::Unit::Percent));
  EXPECT_EQ(fo.x(), beforeFoX);

  auto c = doc.querySelector("#c")->cast<SVGCircleElement>();
  const Lengthd beforeR = c.r();
  c.setR(Lengthd(kNaN, Lengthd::Unit::Px));
  EXPECT_EQ(c.r(), beforeR);
  c.setR(Lengthd(kInf, Lengthd::Unit::Px));
  EXPECT_EQ(c.r(), beforeR);

  auto pg = doc.querySelector("#pg")->cast<SVGPolygonElement>();
  const std::vector<Vector2d> beforePoints = pg.points();
  pg.setPoints({Vector2d(1, 2), Vector2d(kNaN, 4), Vector2d(5, 6)});
  EXPECT_EQ(pg.points(), beforePoints);
  pg.setPoints({Vector2d(1, 2), Vector2d(3, kInf), Vector2d(5, 6)});
  EXPECT_EQ(pg.points(), beforePoints);

  auto tx = doc.querySelector("#tx")->cast<SVGTextElement>();
  const SmallVector<double, 1> beforeRotate = tx.rotateList();
  tx.setRotateList({10.0, kNaN, 30.0});
  EXPECT_THAT(tx.rotateList(), testing::ElementsAreArray(beforeRotate));
  tx.setRotateList({10.0, kInf, 30.0});
  EXPECT_THAT(tx.rotateList(), testing::ElementsAreArray(beforeRotate));

  const SmallVector<Lengthd, 1> beforeX = tx.xList();
  tx.setXList({Lengthd(1, Lengthd::Unit::Px), Lengthd(kNaN, Lengthd::Unit::Px),
               Lengthd(3, Lengthd::Unit::Px)});
  EXPECT_THAT(tx.xList(), testing::ElementsAreArray(beforeX));
  tx.setXList({Lengthd(1, Lengthd::Unit::Px), Lengthd(kInf, Lengthd::Unit::Px),
               Lengthd(3, Lengthd::Unit::Px)});
  EXPECT_THAT(tx.xList(), testing::ElementsAreArray(beforeX));

  auto mk = doc.querySelector("#mk")->cast<SVGMarkerElement>();
  const MarkerOrient beforeOrient = mk.orient();
  mk.setOrient(MarkerOrient::AngleRadians(kNaN));
  EXPECT_EQ(mk.orient(), beforeOrient);
  mk.setOrient(MarkerOrient::AngleRadians(kInf));
  EXPECT_EQ(mk.orient(), beforeOrient);

  auto grp = doc.querySelector("#grp")->cast<SVGGraphicsElement>();
  const Transform2d parentFromEntityBefore = grp.transform();
  Transform2d invalidDestFromSource;
  invalidDestFromSource.data[4] = kNaN;
  grp.setTransform(invalidDestFromSource);
  EXPECT_EQ(grp.transform(), parentFromEntityBefore);
  invalidDestFromSource.data[4] = kInf;
  grp.setTransform(invalidDestFromSource);
  EXPECT_EQ(grp.transform(), parentFromEntityBefore);

  auto lg = doc.querySelector("#lg")->cast<SVGGradientElement>();
  const Transform2d userFromGradientBefore = lg.gradientTransform();
  lg.setGradientTransform(invalidDestFromSource);
  EXPECT_EQ(lg.gradientTransform(), userFromGradientBefore);

  auto pt = doc.querySelector("#pt")->cast<SVGPatternElement>();
  const Transform2d userFromPatternBefore = pt.patternTransform();
  pt.setPatternTransform(invalidDestFromSource);
  EXPECT_EQ(pt.patternTransform(), userFromPatternBefore);

  auto st = doc.querySelector("#st")->cast<SVGStopElement>();
  const float beforeOffset = st.offset();
  const double beforeOpacity = st.stopOpacity();
  st.setOffset(static_cast<float>(kNaN));
  EXPECT_FLOAT_EQ(st.offset(), beforeOffset);
  st.setOffset(static_cast<float>(kInf));
  EXPECT_FLOAT_EQ(st.offset(), beforeOffset);
  st.setStopOpacity(kNaN);
  EXPECT_DOUBLE_EQ(st.stopOpacity(), beforeOpacity);
  st.setStopOpacity(kInf);
  EXPECT_DOUBLE_EQ(st.stopOpacity(), beforeOpacity);

  auto p = doc.querySelector("#p")->cast<SVGPathElement>();
  const RcString beforeD = p.d();
  p.setSpline(PathBuilder().moveTo(Vector2d(0, 0)).lineTo(Vector2d(kInf, 5)).build());
  EXPECT_EQ(p.d(), beforeD);
}

TEST(TypedSetterParityTests, AttributePayloadBudgetRejectsOversizedEditsBeforeMutation) {
  // 1x1 semi-transparent red PNG as a data URL.
  constexpr std::string_view kRedPixelDataUrl =
      "data:image/png;base64,"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJg"
      "gg==";
  source::SourceView view =
      OpenOrFail(std::string(R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">)") +
                 R"(<image id="im" width="10" height="10" href=")" + std::string(kRedPixelDataUrl) +
                 R"("/></svg>)");
  SVGDocument& doc = view.document();

  SVGDocument expectedRedDoc = ParseOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"><rect width="10" height="10" fill="#ff00007f"/></svg>)");
  auto image = doc.querySelector("#im")->cast<SVGImageElement>();
  const RcString sourceBefore(view.sourceText());
  const std::optional<RcString> attrBefore = image.getAttribute("href");
  const RcString hrefBefore = image.href();
  const RendererBitmap snapshotBefore = RenderDocument(doc);
  editor::tests::CompareBitmapToBitmap(snapshotBefore, RenderDocument(expectedRedDoc),
                                       "attr_payload_budget_image_before",
                                       editor::tests::PixelmatchIdentityParams());

  // At the 4x linear multiplier for data URLs, 17 MiB exceeds the default 64 MiB payload budget.
  const std::string oversizedDataUrl =
      "data:image/png;base64," + std::string(17u * 1024u * 1024u, 'A');
  const Expected<void, DomError> err = image.setAttribute("href", oversizedDataUrl);
  ASSERT_THAT(err, testing::Not(Succeeds()));
  EXPECT_EQ(err.error().type, DomErrorType::OperationError);
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_EQ(image.getAttribute("href"), attrBefore);
  EXPECT_EQ(image.href(), hrefBefore);
  editor::tests::CompareBitmapToBitmap(RenderDocument(doc), snapshotBefore,
                                       "attr_payload_budget_image_after_set_attribute",
                                       editor::tests::PixelmatchIdentityParams());

  image.setHref(std::string_view(oversizedDataUrl));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_EQ(image.getAttribute("href"), attrBefore);
  EXPECT_EQ(image.href(), hrefBefore);
  editor::tests::CompareBitmapToBitmap(RenderDocument(doc), snapshotBefore,
                                       "attr_payload_budget_image_after_set_href",
                                       editor::tests::PixelmatchIdentityParams());

  // Find the exact maximum accepted `data-pad` size under the default 64 MiB payload budget.
  std::size_t lo = 900u * 1024u;
  std::size_t hi = 1048576u;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo + 1u) / 2u;
    const std::string candidate(mid, 'x');
    if (image.setAttribute("data-pad", candidate).has_value()) {
      lo = mid;
    } else {
      hi = mid - 1u;
    }
  }
  const std::string maxAccepted(lo, 'x');
  ASSERT_THAT(image.setAttribute("data-pad", maxAccepted), Succeeds());
  ASSERT_EQ(image.getAttribute("data-pad")->size(), lo);

  // One byte above the limit must fail without changing the existing attribute.
  const std::string oneOver(lo + 1u, 'y');
  const Expected<void, DomError> overErr = image.setAttribute("data-pad", oneOver);
  ASSERT_THAT(overErr, testing::Not(Succeeds()));
  EXPECT_EQ(overErr.error().type, DomErrorType::OperationError);
  EXPECT_EQ(image.getAttribute("data-pad")->size(), lo);

  // Shrinking at the limit must succeed.
  ASSERT_THAT(image.setAttribute("data-pad", "small"), Succeeds());
  EXPECT_EQ(image.getAttribute("data-pad"), RcString("small"));

  // Restoring to the exact limit and removing must succeed.
  ASSERT_THAT(image.setAttribute("data-pad", maxAccepted), Succeeds());
  image.removeAttribute("data-pad");
  EXPECT_FALSE(image.hasAttribute("data-pad"));
}

TEST(TypedSetterParityTests, ShrinkingAttributeWithinBudgetSucceeds) {
  source::SourceView::Options viewOpts;
  viewOpts.parseOptions.maximumParsedPayloadSize = 16384;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  const std::string initial(200, 'a');
  const std::string shrunk(190, 'b');
  auto opened = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect data-x=")" + initial + R"("/></svg>)", sink,
      viewOpts);
  ASSERT_FALSE(opened.hasError()) << opened.error();
  source::SourceView view = std::move(opened.result());
  SVGDocument& doc = view.document();
  auto rect = doc.querySelector("rect").value();
  ASSERT_THAT(rect.setAttribute("data-x", shrunk), Succeeds());
  EXPECT_EQ(rect.getAttribute("data-x"), RcString(shrunk));
  EXPECT_NE(view.sourceText().find(shrunk), std::string_view::npos);
}

constexpr std::size_t kSmallPayloadLimit = 16 * 1024;

std::size_t ReservedAttributeBytes(const SVGDocument& document) {
  return document.registry()
      .ctx()
      .get<components::ParsedPayloadResourceBudget>()
      .securityStats()
      .attributeBytes;
}

/// Open \p source with \ref kSmallPayloadLimit.
source::SourceView OpenWithSmallLimit(std::string_view source) {
  source::SourceView::Options options;
  options.parseOptions.maximumParsedPayloadSize = kSmallPayloadLimit;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto opened = source::SourceView::Open(source, sink, options);
  EXPECT_FALSE(opened.hasError()) << (opened.hasError() ? opened.error().reason.str() : "");
  return std::move(opened).result();
}

TEST(TypedSetterParityTests, EditOfAnImageWithADataUrlKeepsItsTypedValues) {
  // The URL fits as opaque data, but would be over the limit if each byte counted like other text.
  const std::string href = "data:image/png;base64," + std::string(1000, 'A');
  source::SourceView view = OpenWithSmallLimit(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><image width="10" height="10" href=")" + href +
      R"("/></svg>)");
  auto image = view.document().querySelector("image")->cast<SVGImageElement>();
  ASSERT_THAT(image.width(), testing::Optional(testing::Eq(Lengthd(10))));

  ASSERT_THAT(image.setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(image.x(), testing::Eq(Lengthd(1)));
  EXPECT_THAT(image.width(), testing::Optional(testing::Eq(Lengthd(10))));
  EXPECT_THAT(image.href(), testing::Eq(std::string_view(href)));
  EXPECT_THAT(ReservedAttributeBytes(view.document()),
              testing::Eq(ReservedAttributeBytes(ParseOrFail(view.sourceText()))));
}

/// Open \p source with \ref OpenWithSmallLimit. Then edit the source so that the value of its
/// `data-x="0"` takes that element over the limit. The text keeps the value and the user is told.
/// The element then has no typed values, like after opening that text.
source::SourceView OpenAndExceedPayloadLimit(std::string_view source) {
  source::SourceView view = OpenWithSmallLimit(source);
  constexpr std::string_view kAttribute = R"(data-x="0")";
  const std::size_t valueOffset = view.sourceText().find(kAttribute) + kAttribute.size() - 2;
  const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
      .start = valueOffset,
      .end = valueOffset + 1,
      .replacement = std::string(300, 'x'),
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(edit.accepted);
  EXPECT_THAT(edit.diagnostic, testing::Ne(std::nullopt));
  return view;
}

/// Expect that the document of \p view looks like after opening its text with the same limit.
void ExpectRendersLikeItsSource(source::SourceView& view, std::string_view label) {
  source::SourceView opened = OpenWithSmallLimit(view.sourceText());
  editor::tests::CompareBitmapToBitmap(RenderDocument(view.document()),
                                       RenderDocument(opened.document()), std::string(label),
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TypedSetterParityTests, SetAttributeOnElementThatStaysOverPayloadLimitChangesNothing) {
  source::SourceView view =
      OpenAndExceedPayloadLimit(R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="8">)"
                                R"(<rect width="10" height="8" fill="red" data-x="0"/></svg>)");
  SVGDocument& document = view.document();
  auto rect = document.querySelector("rect")->cast<SVGRectElement>();
  const std::string sourceBefore(view.sourceText());
  const Lengthd widthBefore = rect.width();
  const RendererBitmap snapshotBefore = RenderDocument(document);

  EXPECT_THAT(rect.setAttribute("width", "5"), IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(view.sourceText(), testing::Eq(sourceBefore));
  EXPECT_THAT(rect.getAttribute("width"), testing::Optional(testing::Eq("10")));
  EXPECT_THAT(rect.width(), testing::Eq(widthBefore));
  editor::tests::CompareBitmapToBitmap(RenderDocument(document), snapshotBefore,
                                       "set_attribute_stays_over_payload_limit",
                                       editor::tests::PixelmatchIdentityParams());

  // Edits work again as soon as the element fits, and the refused call leaves no charge.
  EXPECT_THAT(rect.setAttribute("data-x", "1"), Succeeds());
  EXPECT_THAT(rect.width(), testing::Eq(Lengthd(10)));
  EXPECT_THAT(rect.setAttribute("width", "5"), Succeeds());
  EXPECT_THAT(rect.getAttribute("width"), testing::Optional(testing::Eq("5")));
  EXPECT_THAT(rect.width(), testing::Eq(Lengthd(5)));
  EXPECT_THAT(ReservedAttributeBytes(document),
              testing::Eq(ReservedAttributeBytes(ParseOrFail(view.sourceText()))));
  ExpectParity(view, "set after the element fits");
}

TEST(TypedSetterParityTests, RemoveAttributeOnElementOverPayloadLimitRemovesTypedValue) {
  source::SourceView view =
      OpenAndExceedPayloadLimit(R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="8">)"
                                R"(<rect width="10" height="8" fill="red" data-x="0"/></svg>)");
  SVGDocument& document = view.document();
  auto rect = document.querySelector("rect")->cast<SVGRectElement>();

  rect.removeAttribute("fill");
  EXPECT_THAT(view.sourceText(), testing::Not(testing::HasSubstr("fill")));
  EXPECT_THAT(rect.getAttribute("fill"), testing::Eq(std::nullopt));
  ExpectRendersLikeItsSource(view, "remove_attribute_over_payload_limit");

  rect.removeAttribute("width");
  EXPECT_THAT(rect.getAttribute("width"), testing::Eq(std::nullopt));
  EXPECT_THAT(rect.width(), testing::Eq(SVGRectElement::Create(document).width()));

  // The element fits without its longest attribute, so its charge matches its text.
  rect.removeAttribute("data-x");
  EXPECT_THAT(ReservedAttributeBytes(document),
              testing::Eq(ReservedAttributeBytes(ParseOrFail(view.sourceText()))));
  ExpectParity(view, "remove from an element over the limit");
}

TEST(TypedSetterParityTests, RemoveStyleWithoutRoomForTheOtherPropertiesRemovesTypedValue) {
  source::SourceView::Options options;
  options.parseOptions.maximumParsedPayloadSize = 256 * 1024;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto opened =
      source::SourceView::Open(R"(<svg xmlns="http://www.w3.org/2000/svg" width="12" height="8">)"
                               R"(<rect width="10" height="8" style="fill: blue"/></svg>)",
                               sink, options);
  ASSERT_FALSE(opened.hasError()) << opened.error();
  source::SourceView view = std::move(opened).result();
  SVGDocument& document = view.document();
  SVGElement rect = document.querySelector("rect").value();
  std::string dashes = "1";
  for (int i = 1; i < 300; ++i) {
    dashes += " 1";
  }
  ASSERT_THAT(rect.setAttribute("stroke-dasharray", dashes), Succeeds());

  using Budget = components::ParsedPayloadResourceBudget;
  const auto& budget = document.registry().ctx().get<Budget>();
  const std::size_t bytesLeft =
      options.parseOptions.maximumParsedPayloadSize - budget.securityStats().retainedBytes;
  const std::size_t valueLength =
      (bytesLeft - Budget::kBytesPerAttribute) / Budget::kAttributeBytesPerSourceByte -
      std::string_view("data-x").size();
  ASSERT_THAT(document.svgElement().setAttribute("data-x", std::string(valueLength, 'x')),
              Succeeds());

  rect.removeAttribute("style");
  EXPECT_THAT(rect.getAttribute("style"), testing::Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), testing::Not(testing::HasSubstr("style")));
  SVGDocument expected = ParseOrFail(view.sourceText());
  editor::tests::CompareBitmapToBitmap(RenderDocument(document), RenderDocument(expected),
                                       "remove_style_without_room_for_other_properties",
                                       editor::tests::PixelmatchIdentityParams());
}

/// The text of a style can grow into the bytes that its old value needed in parsed form.
TEST(TypedSetterParityTests, LongerStyleFitsInTheBytesOfALargerParsedStyle) {
  source::SourceView view = OpenWithSmallLimit(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                               R"(<rect width="10" height="8"/></svg>)");
  SVGDocument& document = view.document();
  auto rect = document.querySelector("rect")->cast<SVGRectElement>();

  std::string layers = "mask: 0";
  while (rect.setAttribute("style", layers).has_value()) {
    ASSERT_THAT(layers.size(), testing::Lt(kSmallPayloadLimit));
    layers += ",0";
  }
  const std::size_t oldLength = rect.getAttribute("style").value().size();

  using Budget = components::ParsedPayloadResourceBudget;
  const auto& budget = document.registry().ctx().get<Budget>();
  const std::size_t bytesLeft = kSmallPayloadLimit - budget.securityStats().retainedBytes;
  const std::size_t styleBytes =
      budget.reservedBytes(rect.entityHandle().entity(), Budget::Category::StylePayload);
  const std::size_t addedLength =
      (bytesLeft + styleBytes / 2) / Budget::kAttributeBytesPerSourceByte;
  ASSERT_THAT(addedLength * Budget::kAttributeBytesPerSourceByte, testing::Gt(bytesLeft));
  std::string longer = "fill: red;";
  longer.resize(std::max(longer.size(), oldLength + addedLength), ' ');

  ASSERT_THAT(rect.setAttribute("style", longer), Succeeds());
  EXPECT_THAT(rect.width(), testing::Eq(Lengthd(10)));
  EXPECT_THAT(ReservedAttributeBytes(document),
              testing::Eq(ReservedAttributeBytes(ParseOrFail(view.sourceText()))));
  ExpectParity(view, "longer style with a smaller parsed form");
}

TEST(TypedSetterParityTests, SetTransformOverPayloadLimitChangesNothing) {
  source::SourceView view = OpenWithSmallLimit(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                               R"(<rect width="10" height="8"/></svg>)");
  SVGDocument& document = view.document();
  auto rect = document.querySelector("rect")->cast<SVGRectElement>();

  // Fill the limit, so that no other attribute fits.
  using Budget = components::ParsedPayloadResourceBudget;
  const auto& budget = document.registry().ctx().get<Budget>();
  const std::size_t bytesLeft = kSmallPayloadLimit - budget.securityStats().retainedBytes;
  const std::size_t valueLength =
      (bytesLeft - Budget::kBytesPerAttribute) / Budget::kAttributeBytesPerSourceByte -
      std::string_view("data-x").size();
  ASSERT_THAT(rect.setAttribute("data-x", std::string(valueLength, 'x')), Succeeds());
  const std::string sourceBefore(view.sourceText());

  rect.setTransform(Transform2d::Translate(7.0, 9.0));
  EXPECT_THAT(view.sourceText(), testing::Eq(sourceBefore));
  EXPECT_THAT(rect.getAttribute("transform"), testing::Eq(std::nullopt));
  EXPECT_THAT(rect.transform(), testing::Eq(Transform2d()));
  EXPECT_THAT(rect.width(), testing::Eq(Lengthd(10)));
}

/// Where the element of a \ref StylePayloadLimitCase is.
enum class StylePayloadElement {
  DetachedWithSourceView,  ///< Not in the tree of a document with a source view.
  Detached,                ///< Not in the tree of a document without a source view.
  Attached,                ///< In the tree of a document without a source view.
};

struct StylePayloadLimitCase {
  std::string_view name;
  std::string_view attribute;
  std::string_view smallValue;
  std::string_view longValuePrefix;
  StylePayloadElement element;
};

void PrintTo(const StylePayloadLimitCase& testCase, std::ostream* os) {
  *os << testCase.name;
}

class StylePayloadLimitTests : public testing::TestWithParam<StylePayloadLimitCase> {
protected:
  SVGDocument makeDocument() {
    if (GetParam().element == StylePayloadElement::DetachedWithSourceView) {
      view_ = OpenWithSmallLimit(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
      return view_->document();
    }
    SVGDocument document;
    Registry& registry = document.registry();
    registry.ctx().erase<components::ParsedPayloadResourceBudget>();
    components::ParsedPayloadResourceBudget::Limits limits;
    limits.maximumRetainedBytes = kSmallPayloadLimit;
    registry.ctx().emplace<components::ParsedPayloadResourceBudget>(limits);
    return document;
  }

  static std::size_t MaskLayerCount(const SVGElement& element) {
    const PropertyRegistry* style = element.specifiedStyle();
    return style != nullptr && style->maskImage.get() ? style->maskImage.get()->size() : 0;
  }

private:
  /// Keeps the source view of the document, if it has one.
  std::optional<source::SourceView> view_;
};

INSTANTIATE_TEST_SUITE_P(
    ElementsOutsideTheSource, StylePayloadLimitTests,
    testing::Values(StylePayloadLimitCase{"DetachedStyle", "style", "mask: url(#m)",
                                          "mask: ", StylePayloadElement::DetachedWithSourceView},
                    StylePayloadLimitCase{"DetachedMask", "mask", "url(#m)", "",
                                          StylePayloadElement::DetachedWithSourceView},
                    StylePayloadLimitCase{"DetachedStyleWithoutSourceView", "style",
                                          "mask: url(#m)", "mask: ", StylePayloadElement::Detached},
                    StylePayloadLimitCase{"DetachedMaskWithoutSourceView", "mask", "url(#m)", "",
                                          StylePayloadElement::Detached},
                    StylePayloadLimitCase{"ProgrammaticStyle", "style", "mask: url(#m)",
                                          "mask: ", StylePayloadElement::Attached},
                    StylePayloadLimitCase{"ProgrammaticMask", "mask", "url(#m)", "",
                                          StylePayloadElement::Attached}),
    [](const testing::TestParamInfo<StylePayloadLimitCase>& info) {
      return std::string(info.param.name);
    });

TEST_P(StylePayloadLimitTests, SetAttributeOverTheLimitChangesNothing) {
  const StylePayloadLimitCase& param = GetParam();
  SVGDocument document = makeDocument();
  SVGRectElement rect = SVGRectElement::Create(document);
  if (param.element == StylePayloadElement::Attached) {
    ASSERT_THAT(document.svgElement().appendChild(rect), Succeeds());
  }
  ASSERT_THAT(rect.setAttribute(param.attribute, param.smallValue), Succeeds());
  ASSERT_THAT(MaskLayerCount(rect), testing::Eq(1u));

  std::string manyLayers(param.longValuePrefix);
  for (int i = 0; i < 64; ++i) {
    manyLayers += i == 0 ? "0" : ",0";
  }
  EXPECT_THAT(rect.setAttribute(param.attribute, manyLayers),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(rect.getAttribute(param.attribute), testing::Optional(testing::Eq(param.smallValue)));
  EXPECT_THAT(MaskLayerCount(rect), testing::Eq(1u));

  // INVARIANT: A refused call leaves no charge that would refuse a later value.
  const std::string twoLayers = std::string(param.smallValue) + ",url(#n)";
  EXPECT_THAT(rect.setAttribute(param.attribute, twoLayers), Succeeds());
  EXPECT_THAT(rect.getAttribute(param.attribute), testing::Optional(testing::Eq(twoLayers)));
  EXPECT_THAT(MaskLayerCount(rect), testing::Eq(2u));
}

TEST(TypedSetterParityTests, SetTransformListReturnsFalseOverBudgetAndKeepsOverride) {
  source::SourceView::Options viewOpts;
  viewOpts.parseOptions.maximumParsedPayloadSize = 16384;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto opened = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="10" height="10"/></svg>)",
      sink, viewOpts);
  ASSERT_FALSE(opened.hasError()) << opened.error();
  source::SourceView view = std::move(opened.result());
  SVGDocument& doc = view.document();
  auto rect = doc.querySelector("#r")->cast<SVGGraphicsElement>();
  const Transform2d parentFromEntityAfterDrag = Transform2d::Translate(7.0, 9.0);
  rect.setTransform(parentFromEntityAfterDrag);
  const std::string sourceBefore(view.sourceText());

  std::vector<TransformFunction> huge;
  huge.reserve(400);
  for (int i = 0; i < 400; ++i) {
    huge.push_back(TransformFunction::Translate(Vector2d(i, i)));
  }
  EXPECT_FALSE(rect.setTransformList(huge));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_EQ(rect.transform(), parentFromEntityAfterDrag);
}

TEST(TypedSetterParityTests, UpdateStyleRefusesOverBudgetWithoutMutating) {
  source::SourceView::Options viewOpts;
  viewOpts.parseOptions.maximumParsedPayloadSize = 16384;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto opened =
      source::SourceView::Open(R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">)"
                               R"(<rect id="r" width="8" height="8" style="fill: red"/>)"
                               R"(<rect id="plain" width="8" height="8" fill="red"/></svg>)",
                               sink, viewOpts);
  ASSERT_FALSE(opened.hasError()) << opened.error();
  source::SourceView view = std::move(opened.result());
  SVGDocument& doc = view.document();
  auto& ctx = doc.registry().ctx().get<components::SVGDocumentContext>();

  SVGDocument expectedRedDoc = ParseOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><rect width="8" height="8" fill="red"/></svg>)");
  auto rect = doc.querySelector("#r").value();
  const std::string sourceBefore(view.sourceText());
  const std::optional<RcString> styleBefore = rect.getAttribute("style");
  const RendererBitmap snapshotBefore = RenderDocument(doc);
  editor::tests::CompareBitmapToBitmap(snapshotBefore, RenderDocument(expectedRedDoc),
                                       "update_style_over_budget_before",
                                       editor::tests::PixelmatchIdentityParams());
  const std::uint64_t revBefore = ctx.mutationRevision();

  const std::string huge = "fill: lime; --pad: " + std::string(4000, 'x');
  rect.updateStyle(huge);
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_EQ(rect.getAttribute("style"), styleBefore);
  EXPECT_EQ(rect.entityHandle().get<components::StyleComponent>().properties().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)))));
  EXPECT_EQ(ctx.mutationRevision(), revBefore);
  editor::tests::CompareBitmapToBitmap(RenderDocument(doc), snapshotBefore,
                                       "update_style_over_budget_after_huge",
                                       editor::tests::PixelmatchIdentityParams());

  // Element without an initial style attribute also refuses over-budget updates without mutating.
  auto plain = doc.querySelector("#plain").value();
  const std::uint64_t plainRevBefore = ctx.mutationRevision();
  plain.updateStyle(huge);
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_THAT(plain.getAttribute("style"), testing::Eq(std::nullopt));
  EXPECT_EQ(plain.entityHandle().get<components::StyleComponent>().properties().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)))));
  EXPECT_EQ(ctx.mutationRevision(), plainRevBefore);

  // Control character rejected by XML source editing must roll back DOM, StyleComponent, pixels,
  // and revision cleanly.
  const std::uint64_t ctrlRevBefore = ctx.mutationRevision();
  rect.updateStyle(
      std::string_view("fill: lime; --x: a\x01"
                       "b"));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_EQ(rect.getAttribute("style"), styleBefore);
  EXPECT_EQ(rect.entityHandle().get<components::StyleComponent>().properties().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)))));
  EXPECT_EQ(ctx.mutationRevision(), ctrlRevBefore);
  editor::tests::CompareBitmapToBitmap(RenderDocument(doc), snapshotBefore,
                                       "update_style_over_budget_after_control_char",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TypedSetterParityTests, NumericSettersRejectNonFiniteValues) {
  const double kBadValues[] = {
      std::numeric_limits<double>::quiet_NaN(),
      std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(),
  };
  for (const double bad : kBadValues) {
    SCOPED_TRACE(bad);
    source::SourceView view = OpenOrFail(
        R"(<svg xmlns="http://www.w3.org/2000/svg">)"
        R"(<rect id="r" x="1" y="2" width="10" height="20" rx="3" ry="4"/>)"
        R"(<circle id="c" cx="5" cy="6" r="7"/>)"
        R"(<ellipse id="e" cx="5" cy="6" rx="7" ry="8"/>)"
        R"(<line id="l" x1="1" y1="2" x2="3" y2="4"/>)"
        R"(<path id="p" d="M 0 0 L 10 10" pathLength="50"/>)"
        R"(<filter id="fl" x="1" y="2" width="30" height="40">)"
        R"(<feOffset id="fo" dx="1" dy="2"/>)"
        R"(<feGaussianBlur id="fg" stdDeviation="2"/>)"
        R"(<feComposite id="fc" operator="arithmetic" k1="1" k2="2" k3="3" k4="4"/>)"
        R"(<feDisplacementMap id="fdm" scale="5"/>)"
        R"(<feConvolveMatrix id="fcm" divisor="2" bias="1"/>)"
        R"(<feDiffuseLighting id="fdl" surfaceScale="2" diffuseConstant="1">)"
        R"(<feDistantLight id="fdist" azimuth="10" elevation="20"/></feDiffuseLighting>)"
        R"(<feSpecularLighting id="fsl" surfaceScale="2" specularConstant="1" specularExponent="3">)"
        R"(<fePointLight id="fpt" x="1" y="2" z="3"/></feSpecularLighting>)"
        R"(<feTurbulence id="ft" baseFrequency="0.5"/>)"
        R"(<feSpotLight id="fspot" x="1" y="2" z="3" pointsAtX="4" pointsAtY="5" pointsAtZ="6" )"
        R"(specularExponent="7" limitingConeAngle="8"/>)"
        R"(</filter></svg>)");
    SVGDocument& doc = view.document();
    const std::string before(view.sourceText());
    const Lengthd badLen(bad, Lengthd::Unit::Px);

    auto rect = doc.querySelector("#r")->cast<SVGRectElement>();
    rect.setX(badLen);
    rect.setY(badLen);
    rect.setWidth(badLen);
    rect.setHeight(badLen);
    rect.setRx(badLen);
    rect.setRy(badLen);
    rect.setTransform(Transform2d::Translate(bad, 0.0));

    auto circle = doc.querySelector("#c")->cast<SVGCircleElement>();
    circle.setCx(badLen);
    circle.setCy(badLen);
    circle.setR(badLen);

    auto ellipse = doc.querySelector("#e")->cast<SVGEllipseElement>();
    ellipse.setCx(badLen);
    ellipse.setCy(badLen);
    ellipse.setRx(badLen);
    ellipse.setRy(badLen);

    auto line = doc.querySelector("#l")->cast<SVGLineElement>();
    line.setX1(badLen);
    line.setY1(badLen);
    line.setX2(badLen);
    line.setY2(badLen);

    auto path = doc.querySelector("#p")->cast<SVGPathElement>();
    path.setPathLength(bad);

    auto filter = doc.querySelector("#fl")->cast<SVGFilterElement>();
    filter.setX(badLen);
    filter.setY(badLen);
    filter.setWidth(badLen);
    filter.setHeight(badLen);

    auto fo = doc.querySelector("#fo")->cast<SVGFEOffsetElement>();
    fo.setOffset(bad, 0.0);
    fo.setOffset(0.0, bad);

    auto fg = doc.querySelector("#fg")->cast<SVGFEGaussianBlurElement>();
    fg.setStdDeviation(bad, 1.0);
    fg.setStdDeviation(1.0, bad);

    auto fc = doc.querySelector("#fc")->cast<SVGFECompositeElement>();
    fc.setK1(bad);
    fc.setK2(bad);
    fc.setK3(bad);
    fc.setK4(bad);

    auto fdm = doc.querySelector("#fdm")->cast<SVGFEDisplacementMapElement>();
    fdm.setScale(bad);

    auto fcm = doc.querySelector("#fcm")->cast<SVGFEConvolveMatrixElement>();
    fcm.setDivisor(bad);
    fcm.setBias(bad);

    auto fdl = doc.querySelector("#fdl")->cast<SVGFEDiffuseLightingElement>();
    fdl.setSurfaceScale(bad);
    fdl.setDiffuseConstant(bad);

    auto fdist = doc.querySelector("#fdist")->cast<SVGFEDistantLightElement>();
    fdist.setAzimuth(bad);
    fdist.setElevation(bad);

    auto fsl = doc.querySelector("#fsl")->cast<SVGFESpecularLightingElement>();
    fsl.setSurfaceScale(bad);
    fsl.setSpecularConstant(bad);
    fsl.setSpecularExponent(bad);

    auto fpt = doc.querySelector("#fpt")->cast<SVGFEPointLightElement>();
    fpt.setX(bad);
    fpt.setY(bad);
    fpt.setZ(bad);

    auto ft = doc.querySelector("#ft")->cast<SVGFETurbulenceElement>();
    ft.setBaseFrequency(bad, 0.5);
    ft.setBaseFrequency(0.5, bad);

    auto fspot = doc.querySelector("#fspot")->cast<SVGFESpotLightElement>();
    fspot.setX(bad);
    fspot.setY(bad);
    fspot.setZ(bad);
    fspot.setPointsAtX(bad);
    fspot.setPointsAtY(bad);
    fspot.setPointsAtZ(bad);
    fspot.setSpecularExponent(bad);
    fspot.setLimitingConeAngle(bad);

    EXPECT_EQ(view.sourceText(), before);
  }
}

}  // namespace
}  // namespace donner::svg::tests
