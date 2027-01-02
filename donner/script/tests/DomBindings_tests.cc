#include "donner/script/DomBindings.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/properties/PropertySerialization.h"

using testing::Eq;
using testing::Ge;
using testing::HasSubstr;
using testing::Le;
using testing::Ne;

namespace donner::script {
namespace {

/// Expressions with this document. The variables a, b and c are the elements with these ids.
class DomExpressionTest : public DomBindingsTest,
                          public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(R"(<g id="a" class="x y"><rect id="b" xlink:href="#h" width="5"/>)"
         R"(<text id="c">Hi <tspan>there</tspan></text></g><g id="d" class="y"/>)");
    ASSERT_THAT(run("const [a, b, c, d] = ['a', 'b', 'c', 'd'].map("
                    "    (id) => document.getElementById(id));"
                    "const svg = 'http://www.w3.org/2000/svg';"
                    "const xlink = 'http://www.w3.org/1999/xlink';"
                    "const ids = (list) => list.map((e) => e.id || e.tagName).join();"
                    "const nameOfError = (f) => { try { f(); return 'none'; }"
                    "    catch (e) { return e.name; } };"),
                Eq(std::nullopt));
  }
};

TEST_P(DomExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Tree, DomExpressionTest,
    testing::Values(
        ExpressionCase{"SameObject", "a === document.getElementById('a')", "true"},
        ExpressionCase{"Missing", "document.getElementById('z')", "null"},
        ExpressionCase{"Root", "document.documentElement.tagName", "svg"},
        ExpressionCase{"RootParent", "document.documentElement.parentNode === document", "true"},
        ExpressionCase{"RootParentElement", "document.documentElement.parentElement", "null"},
        ExpressionCase{"Parent", "b.parentNode === a && b.parentElement === a", "true"},
        ExpressionCase{"Children", "ids(a.children)", "b,c"},
        ExpressionCase{"FirstAndLast", "a.firstElementChild.id + a.lastElementChild.id", "bc"},
        ExpressionCase{"Siblings", "b.nextElementSibling.id + c.previousElementSibling.id", "cb"},
        ExpressionCase{"NoSibling", "c.nextElementSibling", "null"},
        ExpressionCase{"OwnerSvg", "b.ownerSVGElement === document.documentElement", "true"},
        ExpressionCase{"OwnerDocument", "b.ownerDocument === document", "true"},
        ExpressionCase{"Contains",
                       "[a.contains(b), a.contains(a), b.contains(a), a.contains(null)]",
                       "true,true,false,false"},
        ExpressionCase{"ContainsDocument", "a.contains(document)", "false"},
        ExpressionCase{"ContainsNothing", "nameOfError(() => a.contains())", "TypeError"},
        ExpressionCase{"IsConnected",
                       "[a.isConnected, document.createElementNS(svg, 'g').isConnected]",
                       "true,false"},
        ExpressionCase{"NodeTypes", "[a.nodeType, document.nodeType]", "1,9"},
        ExpressionCase{"Names", "[b.localName, b.prefix, b.namespaceURI === svg]", "rect,,true"},
        ExpressionCase{"Classes",
                       "[a instanceof SVGElement, a instanceof Element, a instanceof Node,"
                       " a instanceof EventTarget, a instanceof Document]",
                       "true,true,true,true,false"},
        ExpressionCase{"ClassOfRect",
                       "[b instanceof SVGRectElement, b instanceof SVGGeometryElement,"
                       " b instanceof SVGGraphicsElement, b instanceof SVGPathElement]",
                       "true,true,true,false"},
        ExpressionCase{"ClassOfText",
                       "[c instanceof SVGTextElement, c instanceof SVGTextPositioningElement,"
                       " c instanceof SVGTextContentElement, c instanceof SVGGeometryElement]",
                       "true,true,true,false"},
        ExpressionCase{"ClassOfRoot", "document.documentElement.constructor.name", "SVGSVGElement"},
        ExpressionCase{"ClassOfUnknownElement",
                       "document.createElementNS(svg, 'none').constructor.name", "SVGElement"},
        ExpressionCase{"ClassOfCopy", "b.cloneNode().constructor.name", "SVGRectElement"},
        ExpressionCase{
            "PropertyOfClass",
            "(() => { SVGRectElement.prototype.kind = 'rect'; return [b.kind, a.kind]; })()",
            "rect,"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    AnimatedStrings, DomExpressionTest,
    testing::Values(
        ExpressionCase{"ClassName", "[a.className.baseVal, a.className.animVal]", "x y,x y"},
        ExpressionCase{"NoClassName", "'[' + b.className.baseVal + ']'", "[]"},
        ExpressionCase{"SetClassName",
                       "(() => { b.className.baseVal = 'one two';"
                       " return [b.getAttribute('class'), b.classList.contains('two')]; })()",
                       "one two,true"},
        ExpressionCase{"SameObject", "[a.className === a.className, a.className === b.className]",
                       "true,false"},
        ExpressionCase{"Class", "a.className instanceof SVGAnimatedString", "true"},
        ExpressionCase{"AnimatedValueCannotBeSet",
                       "(() => { a.className.animVal = 'z'; return a.className.baseVal; })()",
                       "x y"},
        ExpressionCase{"NoHrefOnRect", "b.href", "undefined"},
        ExpressionCase{
            "HrefOfFilter",
            "(() => { const filter = document.createElementNS(svg, 'filter');"
            " filter.setAttribute('href', '#a'); const before = filter.href.baseVal;"
            " filter.href.baseVal = '#b'; return [before, filter.getAttribute('href')]; })()",
            "#a,#b"},
        ExpressionCase{"NewHref",
                       "(() => { const use = document.createElementNS(svg, 'use');"
                       " use.href.baseVal = '#a'; return use.getAttribute('href'); })()",
                       "#a"},
        ExpressionCase{
            "OldHref",
            "(() => { const use = document.createElementNS(svg, 'use');"
            " a.appendChild(use); use.setAttributeNS(xlink, 'xlink:href', '#b');"
            " const before = use.href.baseVal; use.href.baseVal = '#c';"
            " const result = [before, use.getAttribute('href'),"
            "     use.getAttributeNS(xlink, 'href')];"
            " use.setAttribute('href', '#d'); return [...result, use.href.baseVal]; })()",
            "#b,,#c,#d"},
        ExpressionCase{"Target",
                       "(() => { const link = document.createElementNS(svg, 'a');"
                       " const before = link.target.baseVal; link.target.baseVal = 'x';"
                       " return [before, link.getAttribute('target')]; })()",
                       "_self,x"},
        ExpressionCase{"WrongObject",
                       "nameOfError(() => Object.getOwnPropertyDescriptor("
                       "    SVGAnimatedString.prototype, 'baseVal').get.call(a))",
                       "TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Lengths, DomExpressionTest,
    testing::Values(
        ExpressionCase{"Value",
                       "[b.width.baseVal.value, b.width.baseVal.valueAsString,"
                       " b.width.baseVal.unitType, b.width.animVal.value]",
                       "5,5,1,5"},
        ExpressionCase{"SameObject",
                       "[b.width === b.width, b.width.baseVal === b.width.baseVal,"
                       " b.width.baseVal === b.width.animVal, b.width === b.height]",
                       "true,true,false,false"},
        ExpressionCase{
            "Classes",
            "[b.width instanceof SVGAnimatedLength, b.width.baseVal instanceof SVGLength]",
            "true,true"},
        ExpressionCase{"MissingAttribute", "[b.height.baseVal.value, b.hasAttribute('height')]",
                       "0,false"},
        ExpressionCase{"InitialValues",
                       "[['mask', 'x'], ['mask', 'width'], ['linearGradient', 'x2'],"
                       " ['radialGradient', 'cx'], ['marker', 'markerWidth'], ['feFlood', 'width'],"
                       " ['svg', 'width'], ['line', 'x2']].map(([name, attribute]) =>"
                       "    document.createElementNS(svg, name)[attribute].baseVal.valueAsString)",
                       "-10%,120%,100%,50%,3,100%,100%,0"},
        ExpressionCase{"FocalPointFollowsTheCenter",
                       "(() => { const gradient = document.createElementNS(svg, 'radialGradient');"
                       " const focus = () => [gradient.fx.baseVal.valueAsString,"
                       "     gradient.fy.baseVal.valueAsString];"
                       " const initial = focus(); gradient.setAttribute('cx', '20%');"
                       " gradient.setAttribute('cy', '30%'); const center = focus();"
                       " gradient.setAttribute('fx', 'invalid'); gradient.setAttribute('fy', '5');"
                       " return [...initial, ...center, ...focus()]; })()",
                       "50%,50%,20%,30%,20%,5"},
        ExpressionCase{"FollowsTheAttribute",
                       "(() => { const { baseVal } = b.width; b.setAttribute('width', '2in');"
                       " return [baseVal.value, baseVal.valueInSpecifiedUnits, baseVal.unitType,"
                       "     baseVal.valueAsString]; })()",
                       "192,2,8,2in"},
        ExpressionCase{"InvalidAttribute",
                       "['x', '-1', '1 2', '5foo', ''].map((value) => {"
                       "    b.setAttribute('width', value); return b.width.baseVal.value; })",
                       "0,0,0,0,0"},
        ExpressionCase{"NegativePosition",
                       "(() => { b.setAttribute('x', '-3px'); return b.x.baseVal.value; })()",
                       "-3"},
        ExpressionCase{"OtherUnit",
                       "(() => { b.setAttribute('width', '2rem'); return b.width.baseVal.unitType;"
                       " })()",
                       "0"},
        ExpressionCase{"SetValue",
                       "(() => { b.setAttribute('width', '2in'); b.width.baseVal.value = 7.5;"
                       " return b.getAttribute('width'); })()",
                       "7.5"},
        ExpressionCase{"SetValueInUnits",
                       "(() => { b.setAttribute('width', '2in');"
                       " b.width.baseVal.valueInSpecifiedUnits = 3; return b.getAttribute('width');"
                       " })()",
                       "3in"},
        ExpressionCase{"SetValueAsString",
                       "(() => { b.width.baseVal.valueAsString = '4mm';"
                       " return [b.getAttribute('width'), nameOfError(() => {"
                       "     b.width.baseVal.valueAsString = '4 mm'; }), b.getAttribute('width')];"
                       " })()",
                       "4mm,SyntaxError,4mm"},
        ExpressionCase{
            "NewValue",
            "(() => { b.width.baseVal.newValueSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_PT,"
            "     12); return [b.getAttribute('width'), b.width.baseVal.value]; })()",
            "12pt,16"},
        ExpressionCase{"Convert",
                       "(() => { const { baseVal } = b.width; baseVal.value = 96;"
                       " baseVal.convertToSpecifiedUnits(baseVal.SVG_LENGTHTYPE_IN);"
                       " return b.getAttribute('width'); })()",
                       "1in"},
        ExpressionCase{"WrongUnits",
                       "[0, 11, -1].map((unit) => nameOfError(() =>"
                       "    b.width.baseVal.newValueSpecifiedUnits(unit, 1)))",
                       "NotSupportedError,NotSupportedError,NotSupportedError"},
        ExpressionCase{"NotFinite",
                       "nameOfError(() => { b.width.baseVal.value = NaN; }) +"
                       " b.getAttribute('width')",
                       "TypeError5"},
        ExpressionCase{
            "AnimatedValueIsReadOnly",
            "[(v) => { v.value = 1; }, (v) => { v.valueAsString = '1'; },"
            " (v) => { v.valueInSpecifiedUnits = 1; },"
            " (v) => v.newValueSpecifiedUnits(1, 1), (v) => v.convertToSpecifiedUnits(5)]"
            "    .map((f) => nameOfError(() => f(b.width.animVal))).join('\\n')"
            " + b.getAttribute('width')",
            "NoModificationAllowedError\nNoModificationAllowedError\n"
            "NoModificationAllowedError\nNoModificationAllowedError\n"
            "NoModificationAllowedError5"},
        ExpressionCase{"TextLength",
                       "(() => { c.setAttribute('textLength', '40');"
                       " return c.textLength.baseVal.value; })()",
                       "40"},
        ExpressionCase{"NumberTooLarge", "nameOfError(() => { b.width.baseVal.value = 1e300; })",
                       "TypeError"},
        ExpressionCase{"UnitsAreUnsignedShort",
                       "(() => { b.width.baseVal.newValueSpecifiedUnits(65537, 2);"
                       " return b.getAttribute('width'); })()",
                       "2"},
        ExpressionCase{"MathFunction",
                       "(() => { b.setAttribute('width', 'calc(1px + 5%)');"
                       " const { baseVal } = b.width;"
                       " const before = [baseVal.unitType, baseVal.valueInSpecifiedUnits];"
                       " baseVal.valueInSpecifiedUnits = 5;"
                       " return [...before, b.getAttribute('width'), baseVal.unitType]; })()",
                       "0,0,5,1"},
        ExpressionCase{"Percentages",
                       "(() => { document.documentElement.setAttribute('viewBox', '0 0 200 100');"
                       " const circle = document.createElementNS(svg, 'circle');"
                       " a.appendChild(circle);"
                       " return [[b, 'width'], [b, 'height'], [b, 'x'], [b, 'y'], [circle, 'r'],"
                       "     [c, 'textLength']].map(([element, name]) => {"
                       "    element.setAttribute(name, '50%');"
                       "    return Math.round(element[name].baseVal.value); }); })()",
                       "100,50,100,50,79,100"},
        ExpressionCase{"PercentageOfVerticalText",
                       "(() => { document.documentElement.setAttribute('viewBox', '0 0 200 100');"
                       " c.setAttribute('writing-mode', 'vertical-rl');"
                       " c.setAttribute('textLength', '50%'); return c.textLength.baseVal.value;"
                       " })()",
                       "50"},
        ExpressionCase{"PercentageOfSpanFollowsTheText",
                       "(() => { document.documentElement.setAttribute('viewBox', '0 0 200 100');"
                       " const span = c.firstElementChild;"
                       " span.setAttribute('writing-mode', 'vertical-rl');"
                       " span.setAttribute('textLength', '50%');"
                       " return span.textLength.baseVal.value; })()",
                       "100"},
        ExpressionCase{"ConvertToPercentage",
                       "(() => { document.documentElement.setAttribute('viewBox', '0 0 200 100');"
                       " return ['width', 'height'].map((name) => {"
                       "    b.setAttribute(name, '25'); b[name].baseVal.convertToSpecifiedUnits(2);"
                       "    return b.getAttribute(name); }); })()",
                       "12.5%,25%"},
        ExpressionCase{"FontSize",
                       "(() => { a.setAttribute('font-size', '20'); b.setAttribute('width', '2em');"
                       " return b.width.baseVal.value; })()",
                       "40"},
        ExpressionCase{"PercentageWithoutDocument",
                       "nameOfError(() =>"
                       "    document.createElementNS(svg, 'linearGradient').x2.baseVal.value)",
                       "NotSupportedError"},
        ExpressionCase{"ObjectKeepsTheElement",
                       "(() => { const { baseVal } = document.createElementNS(svg, 'rect').width;"
                       " baseVal.value = 3; return baseVal.value; })()",
                       "3"}),
    CaseName);

/// An element that is not inside a `<text>`, as an expression. `name` is the name of the element.
struct PlaceOutsideText {
  std::string_view name;
  std::string_view element;
};

void PrintTo(const PlaceOutsideText& place, std::ostream* os) {
  *os << place.name;
}

class TextLengthOutsideTextTest
    : public DomBindingsTest,
      public testing::WithParamInterface<std::tuple<std::string_view, PlaceOutsideText>> {};

TEST_P(TextLengthOutsideTextTest, IsZero) {
  const auto& [name, place] = GetParam();
  load(R"(<path id="p" d="M 0 20 H 200"/><tspan>Hi</tspan><textPath href="#p">Hi</textPath>)"
       R"(<text><tspan>Hi</tspan><textPath href="#p">Hi</textPath></text>)");
  ASSERT_THAT(run("const name = '" + std::string(name) + "';"), Eq(std::nullopt));
  EXPECT_THAT(evaluate("(() => { const { baseVal, animVal } = (" + std::string(place.element) +
                       ").textLength; return [baseVal.value, baseVal.unitType, animVal.value];"
                       " })()"),
              Eq("0,1,0"));
}

INSTANTIATE_TEST_SUITE_P(
    Lengths, TextLengthOutsideTextTest,
    testing::Combine(
        testing::Values("tspan", "textPath"),
        testing::Values(PlaceOutsideText{"WithoutParent",
                                         "(() => { const element = document.createElementNS("
                                         "    'http://www.w3.org/2000/svg', name);"
                                         " element.textContent = 'Hi'; return element; })()"},
                        PlaceOutsideText{"BelowSvg", "document.querySelector('svg > ' + name)"},
                        PlaceOutsideText{
                            "TakenOut",
                            "(() => { const element = document.querySelector('text > ' + name);"
                            " if (!(element.textLength.baseVal.value > 0)) return null;"
                            " element.remove(); return element; })()"})),
    [](const auto& info) {
      return std::string(std::get<0>(info.param)) + "_" + std::string(std::get<1>(info.param).name);
    });

INSTANTIATE_TEST_SUITE_P(
    NumbersAndRectangles, DomExpressionTest,
    testing::Values(
        ExpressionCase{"PathLength",
                       "(() => { const { pathLength } = b; const before = pathLength.baseVal;"
                       " pathLength.baseVal = 2.5; return [before, b.getAttribute('pathLength'),"
                       "     pathLength.baseVal, pathLength.animVal, pathLength === b.pathLength];"
                       " })()",
                       "0,2.5,2.5,2.5,true"},
        ExpressionCase{"PathLengthInvalid",
                       "['x', '-1'].map((value) => { b.setAttribute('pathLength', value);"
                       "    return b.pathLength.baseVal; })",
                       "0,0"},
        ExpressionCase{"NoPathLengthOnGroup", "a.pathLength", "undefined"},
        ExpressionCase{"ViewBox",
                       "(() => { const root = document.documentElement;"
                       " root.setAttribute('viewBox', '1 2 3 4'); const { baseVal } = root.viewBox;"
                       " const before = [baseVal.x, baseVal.y, baseVal.width, baseVal.height];"
                       " baseVal.x = -5; baseVal.y = 6; baseVal.width = 7.5;"
                       " root.viewBox.animVal.height = 8;"
                       " return [...before, root.getAttribute('viewBox')]; })()",
                       "1,2,3,4,-5 6 7.5 8"},
        ExpressionCase{"ViewBoxMissing",
                       "['marker', 'pattern', 'symbol', 'view'].map((name) => {"
                       "    const { baseVal } = document.createElementNS(svg, name).viewBox;"
                       "    return [baseVal.x, baseVal.y, baseVal.width, baseVal.height].join(' ');"
                       " })",
                       "0 0 0 0,0 0 0 0,0 0 0 0,0 0 0 0"},
        ExpressionCase{"ViewBoxKeepsItsNumbers",
                       "(() => { const root = document.documentElement;"
                       " root.setAttribute('viewBox', '0.1 0 0.2 1');"
                       " const { width } = root.viewBox.baseVal; root.viewBox.baseVal.y = 5;"
                       " return [width, root.getAttribute('viewBox')]; })()",
                       "0.2,0.1 5 0.2 1"},
        ExpressionCase{"SameRectangle",
                       "(() => { const { viewBox } = document.documentElement;"
                       " return [viewBox === document.documentElement.viewBox,"
                       "     viewBox.baseVal === viewBox.baseVal,"
                       "     viewBox.baseVal === viewBox.animVal,"
                       "     viewBox.baseVal instanceof SVGRect]; })()",
                       "true,true,false,true"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Search, DomExpressionTest,
    testing::Values(
        ExpressionCase{"QuerySelector", "document.querySelector('g > rect').id", "b"},
        ExpressionCase{"QuerySelectorNone", "document.querySelector('circle')", "null"},
        ExpressionCase{"QuerySelectorAll", "ids(document.querySelectorAll('.y'))", "a,d"},
        ExpressionCase{"QueryBelow", "ids(a.querySelectorAll('*'))", "b,c,tspan"},
        ExpressionCase{"Matches", "[a.matches('.x'), d.matches('.x')]", "true,false"},
        ExpressionCase{"Closest", "[b.closest('g').id, b.closest('circle')]", "a,"},
        ExpressionCase{"InvalidSelector", "nameOfError(() => document.querySelector('['))",
                       "SyntaxError"},
        ExpressionCase{"ByTagName", "ids(document.getElementsByTagName('g'))", "a,d"},
        ExpressionCase{"ByTagNameWithRoot", "document.getElementsByTagName('svg').length", "1"},
        ExpressionCase{"ByTagNameBelow", "ids(a.getElementsByTagName('*'))", "b,c,tspan"},
        ExpressionCase{"ByTagNameNS", "ids(document.getElementsByTagNameNS(svg, 'rect'))", "b"},
        ExpressionCase{"ByTagNameOtherNS", "document.getElementsByTagNameNS(xlink, '*').length",
                       "0"},
        ExpressionCase{"ByClassName", "ids(document.getElementsByClassName(' y  x '))", "a"},
        ExpressionCase{"ByRepeatedClassName", "ids(document.getElementsByClassName('y y'))", "a,d"},
        ExpressionCase{"ByNoClassName", "document.getElementsByClassName(' ').length", "0"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Attributes, DomExpressionTest,
    testing::Values(
        ExpressionCase{"Get", "[b.getAttribute('width'), b.getAttribute('height')]", "5,"},
        ExpressionCase{"GetWithPrefix", "b.getAttribute('xlink:href')", "#h"},
        ExpressionCase{"GetNS", "[b.getAttributeNS(xlink, 'href'), b.getAttributeNS(null, 'href')]",
                       "#h,"},
        ExpressionCase{"Has", "[b.hasAttribute('width'), b.hasAttribute('height')]", "true,false"},
        ExpressionCase{"HasNS", "b.hasAttributeNS(xlink, 'href')", "true"},
        ExpressionCase{"Names", "b.getAttributeNames().sort()", "id,width,xlink:href"},
        ExpressionCase{"Set", "(b.setAttribute('width', 7), b.getAttribute('width'))", "7"},
        ExpressionCase{"SetInvalidName", "nameOfError(() => b.setAttribute('a b', ''))",
                       "InvalidCharacterError"},
        ExpressionCase{"SetTooFew", "nameOfError(() => b.setAttribute('width'))", "TypeError"},
        ExpressionCase{
            "SetNS", "(b.setAttributeNS(xlink, 'xlink:href', '#n'), b.getAttribute('xlink:href'))",
            "#n"},
        ExpressionCase{"SetNSWithoutPrefix",
                       "nameOfError(() => d.setAttributeNS(xlink, 'href', ''))",
                       "NotSupportedError"},
        ExpressionCase{"SetNSWithoutNamespace",
                       "nameOfError(() => d.setAttributeNS(null, 'xlink:href', ''))",
                       "NamespaceError"},
        ExpressionCase{"SetNSWithNewPrefix",
                       "(d.setAttributeNS('urn:n', 'n:x', '1'), [d.getAttributeNS('urn:n', 'x'),"
                       " d.getAttribute('xmlns:n')])",
                       "1,urn:n"},
        ExpressionCase{"SetNSWithPrefixOfAnother",
                       "nameOfError(() => d.setAttributeNS('urn:n', 'xlink:x', ''))",
                       "NotSupportedError"},
        ExpressionCase{"NamespaceDeclaration",
                       "[document.documentElement.getAttributeNS("
                       "'http://www.w3.org/2000/xmlns/', 'xmlns') === svg,"
                       " document.documentElement.getAttributeNS(null, 'xmlns')]",
                       "true,"},
        ExpressionCase{"NSOnCopy",
                       "(e => (e.setAttributeNS(xlink, 'xlink:href', '#n'),"
                       " [e.getAttributeNS(xlink, 'href'), e.hasAttribute('xmlns:xlink')]))"
                       "(b.cloneNode(true))",
                       "#n,false"},
        ExpressionCase{"NSOnRemovedElement",
                       "(b.remove(), [b.getAttributeNS(xlink, 'href'),"
                       " b.removeAttributeNS(xlink, 'href'), b.hasAttribute('xlink:href')])",
                       "#h,,false"},
        ExpressionCase{"Remove", "(b.removeAttribute('width'), b.hasAttribute('width'))", "false"},
        ExpressionCase{"RemoveNS",
                       "(b.removeAttributeNS(xlink, 'href'), b.hasAttribute('xlink:href'))",
                       "false"},
        ExpressionCase{"Toggle",
                       "[d.toggleAttribute('z'), d.toggleAttribute('z'), d.toggleAttribute('z', "
                       "false), d.toggleAttribute('z', true), d.getAttribute('z')]",
                       "true,false,false,true,"},
        ExpressionCase{"Id", "(b.id = 'n', document.getElementById('n') === b)", "true"},
        ExpressionCase{"LoneSurrogate", "(b.id = 'x\\ud800y', b.id === 'x\\ufffdy')", "true"},
        ExpressionCase{"Emoji", "(b.id = '\\u{1f600}', b.id === '\\u{1f600}')", "true"},
        ExpressionCase{"TextContent", "c.textContent", "Hi there"},
        ExpressionCase{"SetTextContent", "(c.textContent = 'a<b', [c.textContent, c.children])",
                       "a<b,"},
        ExpressionCase{"SetTextContentNull", "(c.textContent = null, c.textContent)", ""}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    TabIndex, DomExpressionTest,
    testing::Values(
        ExpressionCase{"Default", "[b.tabIndex, b.hasAttribute('tabindex')]", "-1,false"},
        ExpressionCase{"DefaultOfLink",
                       "(() => { const link = document.createElementNS(svg, 'a');"
                       " const before = link.tabIndex; link.setAttribute('href', '#b');"
                       " return [before, link.tabIndex]; })()",
                       "0,0"},
        ExpressionCase{"InvalidValueOnLink",
                       "(() => { const link = document.createElementNS(svg, 'a');"
                       " link.setAttribute('tabindex', 'x'); return link.tabIndex; })()",
                       "0"},
        ExpressionCase{"Set", "(b.tabIndex = 3, [b.tabIndex, b.getAttribute('tabindex')])", "3,3"},
        ExpressionCase{"SetNegative", "(b.tabIndex = -2, [b.tabIndex, b.getAttribute('tabindex')])",
                       "-2,-2"},
        ExpressionCase{"SetConvertsToInteger",
                       "[1.9, '7', undefined, 'x', 2 ** 32 + 5].map("
                       "(value) => (b.tabIndex = value, b.getAttribute('tabindex')))",
                       "1,7,0,0,5"},
        ExpressionCase{"SetThrows",
                       "nameOfError(() => { b.tabIndex = Symbol(); }) + b.hasAttribute('tabindex')",
                       "TypeErrorfalse"},
        ExpressionCase{"SetWithAValueThatRemovesTheElement",
                       "(b.tabIndex = {valueOf: () => (b.parentNode.removeChild(b), 4)},"
                       " [b.tabIndex, b.parentNode === null])",
                       "4,true"},
        ExpressionCase{"OnlyForElements", "'tabIndex' in document", "false"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    ClassList, DomExpressionTest,
    testing::Values(
        ExpressionCase{"SameObject", "a.classList === a.classList", "true"},
        ExpressionCase{"Items", "[a.classList.length, a.classList.item(1), a.classList.item(2)]",
                       "2,y,"},
        ExpressionCase{"Contains", "[a.classList.contains('x'), a.classList.contains('z')]",
                       "true,false"},
        ExpressionCase{"Add", "(a.classList.add('z', 'x'), a.getAttribute('class'))", "x y z"},
        ExpressionCase{"Remove", "(a.classList.remove('x'), a.getAttribute('class'))", "y"},
        ExpressionCase{"Toggle", "[a.classList.toggle('x'), a.classList.toggle('x')]",
                       "false,true"},
        ExpressionCase{"InvalidName", "nameOfError(() => a.classList.add('p q'))",
                       "InvalidCharacterError"},
        ExpressionCase{"EmptyName", "nameOfError(() => a.classList.add(''))", "SyntaxError"},
        ExpressionCase{"OneInvalidNameOfSeveral",
                       "nameOfError(() => a.classList.add('p', 'q r')) + a.getAttribute('class')",
                       "InvalidCharacterErrorx y"},
        ExpressionCase{"ItemWithoutIndex", "nameOfError(() => a.classList.item())", "TypeError"},
        ExpressionCase{"Assign", "(a.classList = 'q', a.classList.value + String(a.classList))",
                       "qq"},
        ExpressionCase{
            "Replace",
            "[a.classList.replace('x', 'z'), a.classList.replace('x', 'w'), a.classList]",
            "true,false,z y"},
        ExpressionCase{"ReplaceErrors",
                       "[['p q', ''], ['p q', 'x'], ['x']].map("
                       "    (names) => nameOfError(() => a.classList.replace(...names)))",
                       "SyntaxError,InvalidCharacterError,TypeError"},
        ExpressionCase{"NoSupportedNames", "nameOfError(() => a.classList.supports('x'))",
                       "TypeError"},
        ExpressionCase{"Index", "[a.classList[0], a.classList['1'], a.classList[2]]", "x,y,"},
        ExpressionCase{
            "NamesThatAreNoIndex",
            "[a.classList['01'], a.classList[-1], a.classList['1.0'],"
            " a.classList[4294967295], a.classList[4294967296], a.classList[Symbol('0')],"
            " a.classList['']]",
            ",,,,,,"},
        ExpressionCase{"IndexExists",
                       "[1 in a.classList, 2 in a.classList, a.classList.hasOwnProperty(0)]",
                       "true,false,true"},
        ExpressionCase{"IndexCannotBeWritten", "(a.classList[0] = 'z', a.classList[0])", "x"},
        ExpressionCase{"IndexOfInheritingObject", "Object.create(a.classList)[1]", "y"},
        ExpressionCase{"MissingIndexCannotBeWritten",
                       "((list) => { list[2] = 'z'; const exists = 2 in list; list.add('w');"
                       "  return [exists, list[2]]; })(a.classList)",
                       "false,w"},
        ExpressionCase{
            "WritingAnIndexInStrictMode",
            "[0, 2].map((i) => nameOfError("
            "    () => { 'use strict'; a.classList[i] = 'z'; })).concat(a.classList.value)",
            "TypeError,TypeError,x y"},
        ExpressionCase{"IndexCannotBeDefined",
                       "[0, 2].map((i) => ["
                       "    nameOfError(() => Object.defineProperty(a.classList, i, {value: 'z'})),"
                       "    Reflect.defineProperty(a.classList, i, {get() { return 'z'; }}),"
                       "    a.classList[i]])",
                       "TypeError,false,x,TypeError,false,"},
        ExpressionCase{"OtherNamesCanBeDefined",
                       "(() => { 'use strict'; const list = a.classList;"
                       "  list.p = 1; list.p = 2; list['01'] = 3; list[4294967295] = 4;"
                       "  Object.defineProperty(list, 'q', {get() { return 5; }});"
                       "  return [list.p, list['01'], list[4294967295], list.q, delete list.p,"
                       "          'p' in list]; })()",
                       "2,3,4,5,true,false"},
        ExpressionCase{"PreventExtensions",
                       "((list) => { Object.preventExtensions(list);"
                       "  return [Reflect.defineProperty(list, 'p', {value: 1}), 'p' in list]; })"
                       "(a.classList)",
                       "false,false"},
        ExpressionCase{"DeleteIndex",
                       "[delete a.classList[0], delete a.classList[2], a.classList[0],"
                       " nameOfError(() => { 'use strict'; delete a.classList[0]; }),"
                       " nameOfError(() => { 'use strict'; delete a.classList[2]; })]",
                       "false,true,x,TypeError,none"},
        ExpressionCase{"ListIndexes",
                       "[Object.keys(a.classList), Object.getOwnPropertyNames(a.classList),"
                       " Object.entries(a.classList), Object.assign([], a.classList)].join('|')",
                       "0,1|0,1|0,x,1,y|x,y"},
        ExpressionCase{"ForInIndexes",
                       "(() => { const names = [];"
                       "  for (const name in a.classList) {"
                       "    if (Object.hasOwn(a.classList, name)) names.push(name);"
                       "  }"
                       "  return names; })()",
                       "0,1"},
        ExpressionCase{"ListIndexesOfEmptyList",
                       "(a.removeAttribute('class'), Reflect.ownKeys(a.classList).length)", "0"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Style, DomExpressionTest,
    testing::Values(
        ExpressionCase{"SameObject", "a.style === a.style", "true"},
        ExpressionCase{"Empty", "[a.style.length, a.style.cssText, a.style.fill]", "0,,"},
        ExpressionCase{"SetProperty",
                       "(a.style.fill = 'red', [a.getAttribute('style'), a.style.fill])",
                       "fill: red;,red"},
        ExpressionCase{"NameWithSeveralWords",
                       "(a.style.strokeWidth = 2, [a.style.strokeWidth, a.style['stroke-width']])",
                       "2,2"},
        ExpressionCase{"GeometryProperty",
                       "(a.style.cx = '4px', a.style.rx = 'auto', a.style.width = '5%',"
                       " [a.style.cx, a.style.getPropertyValue('rx'), a.getAttribute('style')])",
                       "4px,auto,cx: 4px; rx: auto; width: 5%;"},
        ExpressionCase{"InvalidGeometryValue",
                       "(a.style.r = '5px', a.style.r = '-5px', a.style.r = 7, a.style.r)", "5px"},
        ExpressionCase{"InvalidGeometryInAttribute",
                       "(a.setAttribute('style', 'r: -5px; fill: red'),"
                       " [a.style.r, a.getAttribute('style'),"
                       "  (a.style.fill = 'blue', a.getAttribute('style'))])",
                       ",r: -5px; fill: red,fill: blue;"},
        ExpressionCase{"SizeWithoutUnitInAttribute",
                       "(a.setAttribute('style', 'width: 100; height: 0'),"
                       " [a.style.width, a.style.height, a.getAttribute('style'),"
                       "  (a.style.fill = 'red', a.style.width), a.getAttribute('style')])",
                       "100px,0px,width: 100; height: 0,100px,"
                       "width: 100px; height: 0px; fill: red;"},
        ExpressionCase{"ImportantSizeWithoutUnitInAttribute",
                       "(a.setAttribute('style', 'width: 100 !important'), a.style.fill = 'red',"
                       " [a.style.getPropertyPriority('width'), a.getAttribute('style')])",
                       "important,width: 100px !important; fill: red;"},
        ExpressionCase{"StopOpacity",
                       "(a.style.stopOpacity = 0.5,"
                       " [a.style['stop-opacity'], a.style.getPropertyValue('stop-opacity')])",
                       "0.5,0.5"},
        ExpressionCase{"FloodOpacity", "(a.style['flood-opacity'] = '20%', a.style.floodOpacity)",
                       "0.2"},
        ExpressionCase{
            "ReadingKeepsTheAttribute",
            "(a.setAttribute('style', 'fill:#F00;width:5;r:0 ; x:9'),"
            " [a.style.fill, a.style.width, a.style.getPropertyValue('r'), a.style.cssText,"
            "  a.style.item(0), a.style.length, a.getAttribute('style')].join('|'))",
            "rgb(255, 0, 0)|5px|0px|fill: rgb(255, 0, 0); width: 5px; r: 0px;|fill|3|"
            "fill:#F00;width:5;r:0 ; x:9"},
        ExpressionCase{"ReadingAUrlKeepsTheAttribute",
                       "(a.setAttribute('style', 'fill:url( #a )'),"
                       " [a.style.fill, a.style.cssText, a.getAttribute('style')].join('|'))",
                       R"(url("#a")|fill: url("#a");|fill:url( #a ))"},
        ExpressionCase{"WritingGivesAllValuesTheirCanonicalText",
                       "(a.setAttribute('style', 'fill:#F00;other:#F00'), a.style.r = 0,"
                       " a.getAttribute('style'))",
                       "fill: rgb(255, 0, 0); other: #F00; r: 0px;"},
        ExpressionCase{"Transform",
                       "(a.style.transform = 'scale(2)', a.style.transform = 'none 1',"
                       " a.style.transform)",
                       "scale(2)"},
        ExpressionCase{"PropertiesWithoutAccessor",
                       "['cx', 'cy', 'd', 'flood-opacity', 'floodOpacity', 'height', 'r', 'rx',"
                       " 'ry', 'stop-opacity', 'stopOpacity', 'transform', 'width', 'x', 'y']"
                       ".filter((name) => !(name in a.style)).join()",
                       ""},
        ExpressionCase{"ColorScheme",
                       "(a.style.colorScheme = 'light dark', a.style.colorScheme = 'only',"
                       " [a.style.colorScheme, a.getAttribute('style')])",
                       "light dark,color-scheme: light dark;"},
        ExpressionCase{"ClipAndWhiteSpaceCollapse",
                       "(a.style.clip = 'RECT(0 1PX auto 2px)',"
                       " a.style.whiteSpaceCollapse = 'Preserve-Breaks',"
                       " [a.style.clip, a.style.whiteSpaceCollapse, a.style.cssText].join('|'))",
                       "rect(0px, 1px, auto, 2px)|preserve-breaks|clip: rect(0px, 1px, auto, 2px);"
                       " white-space-collapse: preserve-breaks;"},
        ExpressionCase{"RemoveWithEmptyText",
                       "(a.style.fill = 'red', a.style.fill = '', a.getAttribute('style'))", ""},
        ExpressionCase{"RemoveWithNull",
                       "(a.style.fill = 'red', a.style.fill = null, a.getAttribute('style'))", ""},
        ExpressionCase{"UndefinedIsNotAColor",
                       "(a.style.fill = 'red', a.style.fill = undefined,"
                       " a.style.setProperty('fill', undefined), a.style.fill)",
                       "red"},
        ExpressionCase{"SetPropertyWithoutValue",
                       "(a.style.fill = 'red', nameOfError(() => a.style.setProperty('fill')) + "
                       "a.style.fill)",
                       "TypeErrorred"},
        ExpressionCase{"InvalidValue", "(a.style.fill = '!!', a.hasAttribute('style'))", "false"},
        ExpressionCase{"BlankValue",
                       "(a.style.fill = 'red', a.style.fill = ' ',"
                       " a.style.setProperty('fill', '\\t'), a.style.fill)",
                       "red"},
        ExpressionCase{"EmptyValueWithInvalidPriority",
                       "(a.style.fill = 'red', a.style.setProperty('fill', '', 'x'),"
                       " a.style.length)",
                       "0"},
        ExpressionCase{"Functions",
                       "(a.style.setProperty('fill', 'red', 'important'),"
                       " [a.style.getPropertyValue('fill'), a.style.getPropertyPriority('fill'),"
                       "  a.style.item(0), a.style.length, a.style.removeProperty('FILL'),"
                       "  a.style.length])",
                       "red,important,fill,1,red,0"},
        ExpressionCase{"InvalidPriority",
                       "(a.style.setProperty('fill', 'red', 'x'), a.style.length)", "0"},
        ExpressionCase{"CustomProperty",
                       "(a.style.setProperty('--My-x', ' 1 '), a.style.getPropertyValue('--My-x'))",
                       "1"},
        ExpressionCase{"CssText", "(a.style.cssText = 'fill:red;other:y', a.getAttribute('style'))",
                       "fill: red; other: y;"},
        ExpressionCase{"CssTextWithInvalidValue",
                       "(a.style.cssText = 'fill: notacolor; stroke: red', a.style.cssText)",
                       "stroke: red;"},
        ExpressionCase{"Assign", "(a.style = 'opacity: 0.5', a.style.opacity)", "0.5"},
        ExpressionCase{"WrongThis",
                       "nameOfError(() => a.style.setProperty.call(a.classList, 'fill', 'red'))",
                       "TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Changes, DomExpressionTest,
    testing::Values(
        ExpressionCase{"Append", "(a.appendChild(d) === d) + ids(a.children)", "trueb,c,d"},
        ExpressionCase{"InsertBefore", "(a.insertBefore(d, c), ids(a.children))", "b,d,c"},
        ExpressionCase{"InsertBeforeNothing", "nameOfError(() => a.insertBefore(d))", "TypeError"},
        ExpressionCase{"InsertBeforeNull", "(a.insertBefore(d, null), ids(a.children))", "b,c,d"},
        ExpressionCase{"Replace", "(a.replaceChild(d, b) === b) + ids(a.children)", "trued,c"},
        ExpressionCase{"RemoveChild", "(a.removeChild(b) === b) + ids(a.children)", "truec"},
        ExpressionCase{"Remove", "(b.remove(), [b.parentNode, ids(a.children)])", ",c"},
        ExpressionCase{"AppendParent", "nameOfError(() => b.appendChild(a))",
                       "HierarchyRequestError"},
        ExpressionCase{"RemoveOther", "nameOfError(() => a.removeChild(d))", "NotFoundError"},
        ExpressionCase{"AppendText", "nameOfError(() => a.appendChild('text'))", "TypeError"},
        ExpressionCase{"Clone",
                       "[a.cloneNode().children.length, a.cloneNode(true).children.length,"
                       " a.cloneNode(true) === a]",
                       "0,2,false"},
        ExpressionCase{"Create",
                       "(a.appendChild(document.createElementNS(svg, 'circle')), "
                       "ids(document.querySelectorAll('circle')))",
                       "circle"},
        ExpressionCase{"CreateOther",
                       "nameOfError(() => document.createElementNS('urn:other', 'p'))",
                       "NotSupportedError"},
        ExpressionCase{"CreateInvalid", "nameOfError(() => document.createElementNS(svg, '1'))",
                       "InvalidCharacterError"},
        ExpressionCase{"XLinkOnNewElement",
                       "(() => { const use = document.createElementNS(svg, 'use');"
                       " use.setAttributeNS(xlink, 'xlink:href', '#a');"
                       " return use.getAttributeNS(xlink, 'href'); })()",
                       "#a"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Calls, DomExpressionTest,
    testing::Values(
        ExpressionCase{"WrongThis", "nameOfError(() => a.getAttribute.call({}, 'id'))",
                       "TypeError"},
        ExpressionCase{"DocumentFunctionOnElement",
                       "nameOfError(() => document.getElementById.call(a, 'a'))", "TypeError"},
        ExpressionCase{"ElementFunctionOnDocument",
                       "nameOfError(() => a.getAttribute.call(document, 'id'))", "TypeError"},
        ExpressionCase{"GetterOnPrototype",
                       "nameOfError(() => Object.getPrototypeOf(a).ownerSVGElement)", "TypeError"},
        ExpressionCase{"Constructor", "nameOfError(() => new SVGElement())", "TypeError"},
        ExpressionCase{"DOMException",
                       "(() => { try { a.removeChild(d) } catch (e) {"
                       " return [e instanceof DOMException, e.code] } })()",
                       "true,8"},
        ExpressionCase{"DocumentCannotBeReplaced", "(globalThis.document = 1, typeof document)",
                       "object"},
        ExpressionCase{"ArgumentThatRemovesTheElement",
                       "(b.setAttribute('width', { toString() { b.remove(); return '9' } }),"
                       " [b.isConnected, b.getAttribute('width')])",
                       "false,9"}),
    CaseName);

/// A `tabindex` attribute, the number that a script reads, and if the element can take the focus.
struct TabIndexCase {
  std::string_view name;
  std::string_view attribute;
  std::string_view expected;
  bool canTakeFocus;
};

class DomTabIndexTest : public DomBindingsTest, public testing::WithParamInterface<TabIndexCase> {};

/// Scripts and the focus agree on which values are valid.
/// https://html.spec.whatwg.org/multipage/common-microsyntaxes.html#rules-for-parsing-integers
TEST_P(DomTabIndexTest, FollowsTheRulesForIntegers) {
  load(R"(<rect id="a" width="5" height="5" tabindex=")" + std::string(GetParam().attribute) +
       R"("/>)");
  EXPECT_THAT(evaluate("document.getElementById('a').tabIndex"), Eq(GetParam().expected));

  svg::DonnerController controller(*document);
  EXPECT_THAT(controller.focus(document->querySelector("#a").value()), Eq(GetParam().canTakeFocus));
}

INSTANTIATE_TEST_SUITE_P(
    Values, DomTabIndexTest,
    testing::Values(
        TabIndexCase{"Number", "12", "12", true}, TabIndexCase{"Negative", "-2", "-2", true},
        TabIndexCase{"NegativeZero", "-0", "0", true}, TabIndexCase{"PlusSign", "+3", "3", true},
        TabIndexCase{"Spaces", " 4 ", "4", true}, TabIndexCase{"Fraction", "1.5", "1", true},
        TabIndexCase{"TextAfterNumber", "4abc", "4", true},
        TabIndexCase{"Largest", "2147483647", "2147483647", true},
        TabIndexCase{"Smallest", "-2147483648", "-2147483648", true},
        // HTML limits the number only for scripts.
        TabIndexCase{"TooLarge", "2147483648", "-1", true},
        TabIndexCase{"TooSmall", "-2147483649", "-1", true}, TabIndexCase{"Empty", "", "-1", false},
        TabIndexCase{"OnlySpace", " ", "-1", false}, TabIndexCase{"Text", "abc", "-1", false},
        TabIndexCase{"OnlySign", "-", "-1", false}, TabIndexCase{"TwoSigns", "+-5", "-1", false},
        TabIndexCase{"SpaceAfterSign", "- 5", "-1", false},
        TabIndexCase{"NoDigitBeforePoint", ".5", "-1", false}),
    [](const testing::TestParamInfo<TabIndexCase>& info) { return std::string(info.param.name); });

/// Changes by scripts are in the text of a view, as those by C++ code.
TEST_F(DomBindingsTest, ChangesAreWrittenToTheSource) {
  load(R"(<rect id="a"/>)");
  const svg::source::SourceView view = openView();
  EXPECT_THAT(run("const a = document.getElementById('a');"
                  "a.setAttribute('fill', 'red');"
                  "const g = document.createElementNS(a.namespaceURI, 'g');"
                  "a.parentNode.insertBefore(g, a); g.appendChild(a);"),
              Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g><rect id="a" fill="red"/></g>)"));
}

TEST_F(DomBindingsTest, ReadingOneStyleValueMakesNoOtherText) {
  load(R"(<rect id="a" style="fill: #F00; stroke-dasharray: 1 2 3; r: 5px"/>)");
  const std::uint64_t before = svg::PropertySerializationReadsForTesting();
  EXPECT_THAT(evaluate("document.getElementById('a').style.fill"), Eq("rgb(255, 0, 0)"));
  EXPECT_THAT(svg::PropertySerializationReadsForTesting() - before, Eq(1));
}

TEST_F(DomBindingsTest, PropertiesOfAScriptStayOnTheElement) {
  load(R"(<rect id="a"/>)");
  EXPECT_THAT(run("document.getElementById('a').data = { value: 5 }"), Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(evaluate("document.getElementById('a').data.value"), Eq("5"));
}

TEST_F(DomBindingsTest, PropertiesStayInATreeWithTheRootElement) {
  load("<g/>");
  EXPECT_THAT(run("(() => {"
                  "  const root = document.documentElement;"
                  "  const parent = document.createElementNS(root.namespaceURI, 'g');"
                  "  parent.appendChild(root);"
                  "  root.data = 'root'; parent.data = 'parent';"
                  "})()"),
              Eq(std::nullopt));
  bindings->collectRemovedElements();
  EXPECT_THAT(evaluate("[document.documentElement.data,"
                       " document.documentElement.parentNode.data].join()"),
              Eq("root,parent"));
}

TEST_F(DomBindingsTest, ReplacingATextNeedsNoNewNode) {
  ScriptOptions options = TestOptions();
  options.limits.nodes = 0;
  load("<text>old</text><desc/>", std::move(options));
  const svg::source::SourceView view = openView();
  EXPECT_THAT(run("const text = document.querySelector('text');"
                  "text.textContent = 'old'; text.textContent = 'new';"),
              Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), HasSubstr("<text>new</text>"));
  EXPECT_THAT(run("document.querySelector('desc').textContent = 'more'"),
              IsError(ScriptErrorType::NodeLimit));
}

TEST_F(DomBindingsTest, NodeLimitCountsOnlyExistingElements) {
  ScriptOptions options = TestOptions();
  options.limits.nodes = 10;
  load("<g/>", std::move(options));
  EXPECT_THAT(run("const svg = document.documentElement;"
                  "for (let i = 0; i < 100; ++i) {"
                  "  document.createElementNS(svg.namespaceURI, 'g');"
                  "}"),
              Eq(std::nullopt));
  EXPECT_THAT(document->elementCount(), Le(12u));
  EXPECT_THAT(run("for (let i = 0; i < 11; ++i) {"
                  "  svg.appendChild(document.createElementNS(svg.namespaceURI, 'g'));"
                  "}"),
              IsError(ScriptErrorType::NodeLimit));
  EXPECT_THAT(document->elementCount(), Eq(12u));
}

TEST_F(DomBindingsTest, CloneCountsAllItsElements) {
  ScriptOptions options = TestOptions();
  options.limits.nodes = 1000;
  load("<g><g/></g>", std::move(options));
  EXPECT_THAT(run("const svg = document.documentElement;"
                  "for (;;) svg.appendChild(svg.firstElementChild.cloneNode(true))"
                  "    .appendChild(svg.firstElementChild.cloneNode(true));"),
              IsError(ScriptErrorType::NodeLimit));
  EXPECT_THAT(document->elementCount(), Le(1003u));
}

/// Statements that write text again and again.
class DomWriteLimitTest : public DomBindingsTest,
                          public testing::WithParamInterface<std::string_view> {};

TEST_P(DomWriteLimitTest, ReachesTheLimit) {
  ScriptOptions options = TestOptions();
  options.limits.writtenBytes = 10'000;
  load(R"(<text id="a">)" + std::string(100, 'x') + "</text>", std::move(options));
  EXPECT_THAT(run("const a = document.getElementById('a'); const text = 'x'.repeat(100);"
                  "for (let i = 0; i < 90; ++i) {" +
                  std::string(GetParam()) + "}"),
              Eq(std::nullopt));
  EXPECT_THAT(run("for (let i = 0; i < 110; ++i) {" + std::string(GetParam()) + "}"),
              IsError(ScriptErrorType::WriteLimit));
}

INSTANTIATE_TEST_SUITE_P(Functions, DomWriteLimitTest,
                         testing::Values("a.id = text", "a.setAttribute('x', text)",
                                         "a.textContent = text", "a.cloneNode(true)",
                                         "a.classList = text", "a.style = '--a:' + text",
                                         "a.style.setProperty('--a', text)",
                                         "a.classList.replace('b', text)"));

TEST_F(DomBindingsTest, ElementsCannotBeNestedTooDeeply) {
  load("");
  EXPECT_THAT(run("let depth = 0; let last = document.documentElement;"
                  "try { for (;;) {"
                  "  const g = document.createElementNS(last.namespaceURI, 'g');"
                  "  last.appendChild(g); last = g; ++depth;"
                  "} } catch (e) { if (e.name != 'OperationError') throw e; }"),
              Eq(std::nullopt));
  EXPECT_THAT(run("if (depth < 100 || depth > 300) throw depth"), Eq(std::nullopt));
}

/// Creates `chain(n)`: `n` nested elements that are not in the document, as [first, last].
constexpr std::string_view kChain =
    "const svg = 'http://www.w3.org/2000/svg';"
    "const chain = (n) => { const first = document.createElementNS(svg, 'g'); let last = first;"
    "  while (--n > 0) last = last.appendChild(document.createElementNS(svg, 'g'));"
    "  return [first, last]; };";

TEST_F(DomBindingsTest, RemovedElementsCannotBeNestedTooDeeply) {
  load("");
  const std::string script(kChain);
  EXPECT_THAT(run(script + "const [top, bottom] = chain(200); const [small] = chain(50);"
                           "const [large] = chain(60); bottom.appendChild(small);"),
              Eq(std::nullopt));
  for (const char* code : {"bottom.appendChild(large)", "bottom.insertBefore(large, small)",
                           "bottom.replaceChild(large, small)"}) {
    SCOPED_TRACE(code);
    EXPECT_THAT(evaluate("(() => { try { " + std::string(code) +
                         "; return 'done' } catch (e) { return e.name } })()"),
                Eq("OperationError"));
  }
  EXPECT_THAT(evaluate("[small.parentNode === bottom, large.parentNode]"), Eq("true,"));
}

/// Reaches the time limit at different places, also while the height of the new child is measured.
TEST_F(DomBindingsTest, ReachingALimitDoesNotSkipTheCheckOfTheDepth) {
  constexpr int kLevels = 150;
  std::string deep = R"(<g id="deep"/>)";
  std::string chain;
  for (int i = 0; i < kLevels; ++i) {
    deep = "<g>" + deep + "</g>";
    chain = "<g>" + chain + "</g>";
  }
  // The limits are checked once for each 1024 elements, so nine times before the nested ones.
  std::string wide;
  for (int i = 0; i < 10000; ++i) {
    wide += "<g/>";
  }
  document = Parse(deep + R"(<g id="child">)" + wide + chain + "</g>");
  svg::SVGElement root = document->svgElement();
  svg::SVGElement outermost = root.firstChild().value();
  svg::SVGElement child = root.lastChild().value();
  std::vector<ScriptErrorType> errors;
  for (std::uint64_t checks = 1;
       checks <= 40 && (errors.empty() || errors.back() == ScriptErrorType::TimeLimit); ++checks) {
    SCOPED_TRACE(checks);
    ScriptOptions options = TestOptions();
    options.limits.timeChecks = checks;
    bindings.reset();
    bindings = DomBindings::Create(*document, std::move(options));
    // Each run can use all checks. These need only a few, so the limits start at a few as well.
    if (bindings == nullptr || run("const deep = document.getElementById('deep')") ||
        run("const root = document.documentElement") ||
        run("const child = root.lastElementChild")) {
      continue;  // The limit is too small to start.
    }
    // The parent is not in the document, so that the limits of the source do not matter.
    outermost.remove();
    const std::optional<ScriptError> error = run("deep.appendChild(child)");
    ASSERT_THAT(error, Ne(std::nullopt));
    errors.push_back(error->type);
    EXPECT_THAT(child.parentElement(), testing::Optional(Eq(root)));
    ASSERT_THAT(root.insertBefore(outermost, child).has_value(), Eq(true));
  }
  // Four checks come after the measuring, so at least as many time limits are reached inside of it.
  ASSERT_THAT(errors, testing::SizeIs(Ge(9)));
  EXPECT_THAT(errors.back(), Eq(ScriptErrorType::Exception));
}

TEST_F(DomBindingsTest, SearchForManyClassNames) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 1'000'000;
  load(R"(<g id="a"/><g class="n1 n2"/>)", std::move(options));
  EXPECT_THAT(run("let names = ''; for (let i = 0; i < 100000; ++i) names += 'n' + i + ' ';"
                  "document.getElementById('a').setAttribute('class', names);"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("document.getElementsByClassName(names).length"), Eq("1"));
}

TEST_F(DomBindingsTest, SearchForOneClassNameManyTimes) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 1'000'000;
  load(R"(<g class="n1"/><g class="n1 n2"/>)", std::move(options));
  EXPECT_THAT(evaluate("document.getElementsByClassName('n1 '.repeat(1000000)).length"), Eq("2"));
}

TEST_F(DomBindingsTest, SearchChecksTheLimits) {
  ScriptOptions options = TestOptions();
  options.limits.timeChecks = 500;
  load("", std::move(options));
  EXPECT_THAT(run("document.getElementsByClassName('n '.repeat(1000000))"),
              IsError(ScriptErrorType::TimeLimit));
}

TEST_F(DomBindingsTest, NodeLimitCountsCopiedTexts) {
  std::string text;
  for (int i = 0; i < 90; ++i) {
    text += "<![CDATA[x]]>";
  }
  ScriptOptions options = TestOptions();
  options.limits.nodes = 1000;
  load("<g>" + text + "</g>", std::move(options));
  EXPECT_THAT(run("const g = document.querySelector('g'); const kept = [];"
                  "for (let i = 0; i < 10; ++i) kept.push(g.cloneNode(true));"),
              Eq(std::nullopt));
  EXPECT_THAT(document->nodeCount(), Eq(92u + 910u));
  EXPECT_THAT(run("kept.push(g.cloneNode(true))"), IsError(ScriptErrorType::NodeLimit));
  EXPECT_THAT(document->nodeCount(), Eq(92u));
}

TEST_F(DomBindingsTest, ShallowCloneCountsOnlyOneElement) {
  ScriptOptions options = TestOptions();
  options.limits.nodes = 200;
  options.limits.writtenBytes = 1000;
  load("<text>" + std::string(500, 'x') + "</text>", std::move(options));
  EXPECT_THAT(run("const text = document.querySelector('text');"
                  "for (let i = 0; i < 10; ++i) text.cloneNode()"),
              Eq(std::nullopt));
  EXPECT_THAT(run("for (let i = 0; i < 1000; ++i) text.cloneNode()"),
              IsError(ScriptErrorType::WriteLimit));
}

/// Statements that a script runs again and again, in calls of its own. They write much, but the
/// document always has little text.
TEST_F(DomBindingsTest, TextLimitDoesNotCountReplacedText) {
  ScriptOptions options = TestOptions();
  options.limits.textBytes = 10'000;
  load(R"(<text id="a"/>)", std::move(options));
  ASSERT_THAT(run("const a = document.getElementById('a'); const text = 'x'.repeat(1000);"
                  "const g = document.createElementNS(a.namespaceURI, 'g'); let i = 0;"),
              Eq(std::nullopt));
  for (const char* code :
       {"a.setAttribute('x', text)", "g.setAttribute('x', text)", "g.id = text + i++",
        "a.textContent = text", "g.style.setProperty('--a', text)",
        "document.createElementNS(a.namespaceURI, 'g').id = text", "g.cloneNode(true)"}) {
    SCOPED_TRACE(code);
    for (int i = 0; i < 30; ++i) {
      ASSERT_THAT(run(code), Eq(std::nullopt)) << i;
    }
  }
}

/// Statements that add text which the document or the script keeps.
class DomTextLimitTest : public DomBindingsTest,
                         public testing::WithParamInterface<std::string_view> {};

TEST_P(DomTextLimitTest, ManyCallsReachTheLimit) {
  ScriptOptions options = TestOptions();
  options.limits.textBytes = 100'000;
  load(R"(<text id="a" class="b">text</text>)", std::move(options));
  ASSERT_THAT(run("const a = document.getElementById('a'); const text = 'x'.repeat(1000);"
                  "const svg = a.namespaceURI; const kept = []; let i = 0;"
                  "const g = document.createElementNS(svg, 'g');"
                  "const large = document.createElementNS(svg, 'g'); large.id = text;"),
              Eq(std::nullopt));
  std::optional<ScriptError> error;
  int calls = 0;
  for (; calls < 1000 && !error; ++calls) {
    error = run(GetParam());
  }
  EXPECT_THAT(error, IsError(ScriptErrorType::WriteLimit));
  EXPECT_THAT(calls, Ge(40));
}

INSTANTIATE_TEST_SUITE_P(
    Functions, DomTextLimitTest,
    testing::Values("g.setAttribute('a' + i++, text)", "a.setAttribute('a' + i++, text)",
                    "g.setAttribute('a' + i++, '')", "g.classList.add(text + i++)",
                    "g.style.setProperty('--a' + i++, text)", "kept.push(large.cloneNode())",
                    "kept.push(document.createElementNS(svg, text))"));

/// One long string takes memory again for each argument that a function copies.
TEST_F(DomBindingsTest, MemoryLimitCountsCopiesOfArguments) {
  for (const char* function : {"add", "remove"}) {
    SCOPED_TRACE(function);
    ScriptOptions options = TestOptions();
    options.limits.memoryBytes = 4 * 1024 * 1024;
    load(R"(<g id="a"/>)", std::move(options));
    const std::string call = "document.getElementById('a').classList." + std::string(function);
    EXPECT_THAT(run("const names = (n) => Array(n).fill('x'.repeat(250000));"
                    "for (let i = 0; i < 5; ++i) {"
                    "  try { " +
                    call +
                    "('', ...names(10)); throw 'no error'; }"
                    "  catch (e) { if (e.name != 'SyntaxError') throw e; }"
                    "}"),
                Eq(std::nullopt));
    EXPECT_THAT(run(call + "('', ...names(20))"), IsError(ScriptErrorType::MemoryLimit));
  }
}

/// Calls of functions that convert a long argument and then another one, which can run a script.
class DomArgumentMemoryTest : public DomBindingsTest,
                              public testing::WithParamInterface<std::string_view> {};

TEST_P(DomArgumentMemoryTest, CallsInsideOfCallsReachTheLimit) {
  load(R"(<g id="a"/>)");
  EXPECT_THAT(run("const a = document.getElementById('a'); const text = 'x'.repeat(1000000);"
                  "const nested = { toString() { " +
                  std::string(GetParam()) + "; return 'x'; } };" + std::string(GetParam())),
              IsError(ScriptErrorType::MemoryLimit));
}

INSTANTIATE_TEST_SUITE_P(
    Functions, DomArgumentMemoryTest,
    testing::Values("a.setAttribute(text, nested)", "a.setAttributeNS(text, nested, '')",
                    "a.getAttributeNS(text, nested)", "a.classList.add(text, nested)",
                    "a.classList.replace(text, nested)", "a.style.setProperty(text, nested)",
                    "document.createElementNS(text, nested)",
                    "a.addEventListener(text, () => {}, {get once() { nested.toString(); }})",
                    "a.removeEventListener(text, null, {get capture() { nested.toString(); }})"));

/// A script cannot go on after a limit by catching the error of a DOM function.
TEST_F(DomBindingsTest, ScriptCannotCatchALimit) {
  ScriptOptions options = TestOptions();
  options.limits.writtenBytes = 100;
  load(R"(<g id="a"/>)", std::move(options));
  EXPECT_THAT(run("const a = document.getElementById('a');"
                  "try { a.id = 'x'.repeat(200); } catch {} finally { a.id = 'b'; }"),
              IsError(ScriptErrorType::WriteLimit));
  EXPECT_THAT(document->getElementById("a"), Ne(std::nullopt));
}

/// A script keeps a removed element until a collection, so there must be one before a small limit.
/// The object of an element needs at least 120 bytes, so fewer than 9000 fit.
TEST_F(DomBindingsTest, SmallMemoryLimitWithManyRemovedElements) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 1024 * 1024;
  options.limits.nodes = 1'000'000;
  options.limits.timeChecks = 10'000'000;
  load("", std::move(options));
  EXPECT_THAT(run("const uri = document.documentElement.namespaceURI;"
                  "for (let i = 0; i < 15000; ++i) document.createElementNS(uri, 'g').data = i;"),
              Eq(std::nullopt));
}

TEST_F(DomBindingsTest, InvalidAttributeNamesChangeNothing) {
  load(R"(<rect id="a"/>)");
  const svg::source::SourceView view = openView();
  const std::string source(view.sourceText());
  EXPECT_THAT(run("const a = document.getElementById('a');"
                  "function nameOfError(f) { try { f(); } catch (e) { return e.name; } }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("[nameOfError(() => a.setAttributeNS('urn:n', 'n:a b', '1')),"
                       " nameOfError(() => a.setAttributeNS('', 'n:a b', '1')),"
                       " nameOfError(() => a.toggleAttribute('a b', false)),"
                       " a.getAttributeNames().join(' ')].join()"),
              Eq("InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,id"));
  EXPECT_THAT(view.sourceText(), Eq(source));
}

/// The objects of the elements stay until the engine ends, so they count in its memory.
TEST_F(DomBindingsTest, SearchEndsAtTheFirstElementThatDoesNotFit) {
  constexpr std::size_t kLimit = 512 * 1024;
  std::string contents;
  for (int i = 0; i < 6000; ++i) {
    contents += "<g/>";
  }
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = kLimit;
  load(contents, std::move(options));

  std::size_t memoryUsed = 0;
  // The engine ends after the outer call, so its memory can still be read after the search.
  const std::optional<ScriptError> error = bindings->engine().call([&](JSContext*) {
    EXPECT_THAT(run("document.querySelectorAll('*')"), IsError(ScriptErrorType::Stopped));
    memoryUsed = bindings->engine().memoryUsed();
    return true;
  });
  EXPECT_THAT(error, IsError(ScriptErrorType::MemoryLimit));
  EXPECT_THAT(memoryUsed, testing::AllOf(testing::Gt(kLimit / 2), testing::Lt(kLimit * 9 / 8)));
}

TEST_F(DomBindingsTest, TooLittleMemory) {
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 64 * 1024;
  EXPECT_THAT(DomBindings::Create(Parse(""), std::move(options)), testing::IsNull());
}

/// Objects for many elements do not fit, but the engine ends in an orderly way. Ten searches find
/// them.
TEST_F(DomBindingsTest, MemoryLimitWithElements) {
  std::string contents;
  for (int i = 0; i < 2000; ++i) {
    contents += i % 200 == 0 ? "<g>" : "";
    contents += "<g/>";
    contents += i % 200 == 199 ? "</g>" : "";
  }
  ScriptOptions options = TestOptions();
  options.limits.memoryBytes = 512 * 1024;
  load(contents, std::move(options));
  EXPECT_THAT(
      run("const all = document.documentElement.children.map((g) => g.querySelectorAll('*'));"
          "for (const g of all.flat()) g.x = 'y' + g"),
      IsError(ScriptErrorType::MemoryLimit));
  EXPECT_THAT(document->elementCount(), Eq(2011u));
}

TEST_F(DomBindingsTest, ElementFromPointUsesViewportCoordinatesAndHitRules) {
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> parsed = svg::parser::SVGParser::ParseSVG(
      R"svg(<svg id="root" xmlns="http://www.w3.org/2000/svg"
                 width="200" height="100" viewBox="0 0 100 50">
              <defs><rect id="defRect" x="0" y="0" width="10" height="10" fill="green"/></defs>
              <clipPath id="clip"><rect x="60" y="0" width="20" height="50"/></clipPath>
              <rect id="back" x="10" y="10" width="20" height="20" fill="red"/>
              <rect id="hidden" x="10" y="10" width="20" height="20" fill="blue"
                    pointer-events="none"/>
              <rect id="clipped" x="60" y="10" width="40" height="20" fill="purple"
                    clip-path="url(#clip)"/>
              <use id="u" href="#defRect" x="40" y="10"/>
            </svg>)svg",
      warnings);
  ASSERT_THAT(parsed, NoParseError());
  document = std::move(parsed).result();
  bindings = DomBindings::Create(*document, TestOptions());
  ASSERT_THAT(bindings, testing::NotNull());

  // Canvas is 200x100 over viewBox 100x50 (2x scale).
  EXPECT_THAT(evaluate("document.elementFromPoint(40, 40).id"), Eq("back"));
  EXPECT_THAT(evaluate("document.elementFromPoint('40', '40').id"), Eq("back"));
  EXPECT_THAT(evaluate("document.elementFromPoint(90, 30).id"), Eq("u"));
  EXPECT_THAT(evaluate("document.elementFromPoint(140, 40).id"), Eq("clipped"));
  EXPECT_THAT(evaluate("document.elementFromPoint(180, 40).id"), Eq("root"));
  EXPECT_THAT(evaluate("document.elementFromPoint(0, 0).id"), Eq("root"));
  EXPECT_THAT(evaluate("document.elementFromPoint(200, 100).id"), Eq("root"));
  EXPECT_THAT(evaluate("document.elementFromPoint(-1, 10)"), Eq("null"));
  EXPECT_THAT(evaluate("document.elementFromPoint(10, -1)"), Eq("null"));
  EXPECT_THAT(evaluate("document.elementFromPoint(201, 10)"), Eq("null"));
  EXPECT_THAT(evaluate("document.elementFromPoint(10, 101)"), Eq("null"));
  EXPECT_THAT(run("function errorName(f) { try { f(); return 'ok'; } catch (e) { return e.name; }"
                  " }"),
              Eq(std::nullopt));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint(NaN, 10))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint(10, NaN))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint(Infinity, 10))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint(10, -Infinity))"),
              Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint(10))"), Eq("TypeError"));
  EXPECT_THAT(evaluate("errorName(() => document.elementFromPoint.call({}, 1, 1))"),
              Eq("TypeError"));
}

}  // namespace
}  // namespace donner::script
