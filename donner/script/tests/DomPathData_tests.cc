#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "donner/base/RcString.h"
#include "donner/script/DomBindings.h"
#include "donner/script/tests/DomBindingsTestUtils.h"

using testing::Eq;

namespace donner::script {
namespace {

constexpr std::string_view kDocument = R"svg(
    <path id="p" d="m 10 20 h 10 a 5 5 0 0 1 10 0 z"/>
    <path id="styled" d="M 0 0 L 10 10" style="d: path('M 1 1 L 2 2')"/>
    <path id="onlyStyle" style="d: path('M 1 1 L 2 2')"/>
    <path id="unfinished" d="M 10 20 L"/>
    <path id="noMoveto" d="Z"/>
    <path id="huge" d="M -1e308 0 Q 1e308 0 1e308 0"/>
    <rect id="r"/>)svg";

constexpr std::string_view kFunctions = R"js(
  function byId(id) { return document.getElementById(id); }
  function nameOfError(f) { try { f(); return 'none'; } catch (e) { return e.name; } }
  function segment(type, ...values) { return {type, values}; }

  // A new path, which has the data `M 9 9`.
  function create() {
    const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    path.setPathData([segment('M', 9, 9)]);
    return path;
  }

  // The attribute after a path gets new segments.
  function write(segments) {
    const path = create();
    path.setPathData(segments);
    return path.getAttribute('d');
  }

  // The error for invalid segments, and the attribute after it.
  function refuse(segments) {
    const path = create();
    return nameOfError(() => path.setPathData(segments)) + ', ' + path.getAttribute('d');
  }

  function show(segments) {
    return segments.map((s) => [s.type, ...s.values].join(' ')).join(' ');
  }
)js";

class PathDataExpressionTest : public DomBindingsTest,
                               public testing::WithParamInterface<ExpressionCase> {
protected:
  void SetUp() override {
    load(kDocument);
    ASSERT_THAT(run(kFunctions), Eq(std::nullopt));
  }
};

TEST_P(PathDataExpressionTest, HasValue) {
  EXPECT_THAT(evaluate(GetParam().expression), Eq(GetParam().expected));
}

INSTANTIATE_TEST_SUITE_P(
    Read, PathDataExpressionTest,
    testing::Values(
        ExpressionCase{"AsWritten", "show(byId('p').getPathData())",
                       "m 10 20 h 10 a 5 5 0 0 1 10 0 Z"},
        ExpressionCase{"Normalized",
                       "/^MLC+Z$/.test("
                       "    byId('p').getPathData({normalize: true}).map((s) => s.type).join(''))",
                       "true"},
        ExpressionCase{"Settings",
                       "[undefined, null, {}, () => {}, {normalize: 0}, {normalize: 'x'}].map("
                       "    (settings) => byId('p').getPathData(settings)[1].type)",
                       "h,h,h,h,h,L"},
        ExpressionCase{"SettingsAreNoObject",
                       "[show(byId('unfinished').getPathData()),"
                       " nameOfError(() => byId('p').getPathData(42))]",
                       "M 10 20,TypeError"},
        ExpressionCase{"SettingsThrow",
                       "[show(byId('unfinished').getPathData()),"
                       " nameOfError(() => byId('p').getPathData("
                       "    {get normalize() { throw new RangeError(); }}))]",
                       "M 10 20,RangeError"},
        ExpressionCase{"SettingsRemoveTheElement",
                       "show(byId('unfinished').getPathData("
                       "    {get normalize() { byId('unfinished').remove(); return true; }}))",
                       "M 10 20"},
        ExpressionCase{"SettingsChangeTheElement",
                       "show(byId('p').getPathData("
                       "    {get normalize() { byId('p').setAttribute('d', 'm 1 2'); }}))",
                       "m 1 2"},
        ExpressionCase{"UntilTheError", "show(byId('unfinished').getPathData())", "M 10 20"},
        ExpressionCase{"WithoutMoveto", "byId('noMoveto').getPathData().length", "0"},
        ExpressionCase{"IgnoresStyle",
                       "[false, true].map((normalize) =>"
                       "    show(byId('styled').getPathData({normalize})))",
                       "M 0 0 L 10 10,M 0 0 L 10 10"},
        ExpressionCase{"OnlyStyle",
                       "[false, true].map((normalize) =>"
                       "    byId('onlyStyle').getPathData({normalize}).length)",
                       "0,0"},
        ExpressionCase{"NewObjects",
                       "(() => { const [a, b] = [byId('p').getPathData(), byId('p').getPathData()];"
                       "  return [a === b, a[0] === b[0], a[0].values === b[0].values]; })()",
                       "false,false,false"},
        ExpressionCase{"LargeQuadraticStaysFinite",
                       "byId('huge').getPathData({normalize: true}).flatMap((s) => s.values)"
                       "    .every(Number.isFinite)",
                       "true"},
        ExpressionCase{"OnlyForPaths",
                       "[byId('p').getPathData().length, 'getPathData' in byId('r'),"
                       " nameOfError(() => byId('p').getPathData.call(byId('r'))),"
                       " nameOfError(() => byId('p').setPathData.call(byId('r'), []))]",
                       "4,false,TypeError,TypeError"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Write, PathDataExpressionTest,
    testing::Values(
        ExpressionCase{"AllTypes",
                       "write([segment('M', 0, 0), segment('L', 1, 2), segment('H', 3),"
                       "       segment('V', 4), segment('C', 1, 2, 3, 4, 5, 6),"
                       "       segment('S', 1, 2, 3, 4), segment('Q', 1, 2, 3, 4),"
                       "       segment('T', 5, 6), segment('A', 1, 2, 3, 0, 1, 4, 5),"
                       "       segment('Z')])",
                       "M 0 0 L 1 2 H 3 V 4 C 1 2 3 4 5 6 S 1 2 3 4 Q 1 2 3 4 T 5 6 "
                       "A 1 2 3 0 1 4 5 Z"},
        ExpressionCase{"RelativeTypes",
                       "write([segment('m', 0, 0), segment('l', 1, 2), segment('h', 3),"
                       "       segment('v', 4), segment('c', 1, 2, 3, 4, 5, 6),"
                       "       segment('s', 1, 2, 3, 4), segment('q', 1, 2, 3, 4),"
                       "       segment('t', 5, 6), segment('a', 1, 2, 3, 0, 1, 4, 5)])",
                       "m 0 0 l 1 2 h 3 v 4 c 1 2 3 4 5 6 s 1 2 3 4 q 1 2 3 4 t 5 6 "
                       "a 1 2 3 0 1 4 5"},
        ExpressionCase{"ClosepathIsUppercase", "write([segment('M', 5, 5), segment('z')])",
                       "M 5 5 Z"},
        ExpressionCase{"OwnResult",
                       "(() => { const path = create(); path.setPathData(byId('p').getPathData());"
                       "  return path.getAttribute('d'); })()",
                       "m 10 20 h 10 a 5 5 0 0 1 10 0 Z"},
        ExpressionCase{"Numbers", "write([segment('M', '10', -0), segment('L', 0.1, -1.5e-7)])",
                       "M 10 0 L 0.1 -1.5e-7"},
        ExpressionCase{"LargeNumber", "write([segment('M', 1e30, -2e19)])",
                       "M 1e+30 -20000000000000000000"},
        ExpressionCase{"LargeNumberReadsBack",
                       "(() => { const path = create();"
                       "  path.setPathData([segment('M', 1e30, 3e38)]);"
                       "  return path.getPathData()[0].values; })()",
                       "1e+30,3e+38"},
        ExpressionCase{"Empty", "write([])", "null"},
        ExpressionCase{"NothingToRemove",
                       "(() => { const path = create(); path.removeAttribute('d');"
                       "  path.setPathData([]); return path.hasAttribute('d'); })()",
                       "false"}),
    CaseName);

// SPEC: Web IDL: a `sequence` comes from the iterator of an object, and the members of a dictionary
// are read in the order of their names.
INSTANTIATE_TEST_SUITE_P(
    Convert, PathDataExpressionTest,
    testing::Values(
        ExpressionCase{"Generator",
                       "write((function*() { yield segment('M', 1, 2); yield segment('Z'); })())",
                       "M 1 2 Z"},
        ExpressionCase{"SetOfValues", "write([{type: 'M', values: new Set([1, 2])}])", "M 1 2"},
        ExpressionCase{"TypedArray", "write([{type: 'M', values: new Float32Array([7, 8])}])",
                       "M 7 8"},
        ExpressionCase{"TypeAsText",
                       "write([{type: {toString() { return 'M'; }}, values: [1, 2]}])", "M 1 2"},
        ExpressionCase{"Order",
                       "(() => { const log = [];"
                       "  write([{get values() { log.push('values'); return [1, 2]; },"
                       "          get type() { log.push('type'); return 'M'; }}]);"
                       "  return log; })()",
                       "type,values"},
        ExpressionCase{"LengthWithoutIterator", "refuse({length: 1, 0: segment('M', 1, 1)})",
                       "TypeError, M 9 9"},
        ExpressionCase{"ValuesWithoutIterator",
                       "refuse([{type: 'M', values: {length: 2, 0: 1, 1: 1}}])",
                       "TypeError, M 9 9"},
        ExpressionCase{"NoSequence",
                       "[null, {}, 5, 'M', [null], [5]].map(refuse).every("
                       "    (result) => result === 'TypeError, M 9 9')",
                       "true"},
        ExpressionCase{"MissingMembers",
                       "[[{}], [{values: [0, 0]}], [{type: 'M'}], [{type: 'M', values: 5}]]"
                       "    .map(refuse).every((result) => result === 'TypeError, M 9 9')",
                       "true"},
        ExpressionCase{"SymbolAsValue", "refuse([segment('M', Symbol(), 0)])", "TypeError, M 9 9"},
        ExpressionCase{"MissingArgument",
                       "[write([segment('M', 1, 2)]), nameOfError(() => create().setPathData())]",
                       "M 1 2,TypeError"},
        ExpressionCase{"ErrorAfterInvalidSegment",
                       "refuse([segment('M', 0, 0), segment('X'), {type: 'L'}])",
                       "TypeError, M 9 9"},
        ExpressionCase{"IteratorThrows",
                       "refuse((function*() { yield segment('M', 0, 0); throw new RangeError(); })"
                       "       ())",
                       "RangeError, M 9 9"},
        ExpressionCase{"IteratorIsNoObject", "refuse({[Symbol.iterator]() { return 1; }})",
                       "TypeError, M 9 9"},
        ExpressionCase{"IteratorResultIsNoObject",
                       "refuse({[Symbol.iterator]() { return {next() { return 1; }}; }})",
                       "TypeError, M 9 9"},
        ExpressionCase{"SymbolIsReplaced",
                       "(() => { const old = globalThis.Symbol; globalThis.Symbol = null;"
                       "  try { return write(new Set([segment('M', 1, 2)])); }"
                       "  finally { globalThis.Symbol = old; } })()",
                       "M 1 2"},
        ExpressionCase{"RemovesTheElement",
                       "(() => { const path = byId('p');"
                       "  path.setPathData([{get type() { path.remove(); return 'M'; },"
                       "                     values: [1, 2]}]);"
                       "  return path.getAttribute('d'); })()",
                       "M 1 2"}),
    CaseName);

// SPEC: The draft does not say what happens with an invalid segment. Browsers and the web platform
// tests use the segments before it, as for an error in the attribute.
INSTANTIATE_TEST_SUITE_P(
    StopAt, PathDataExpressionTest,
    testing::Values(
        ExpressionCase{"UnknownTypes",
                       "['X', ' L', 'L ', '', 'LL', 'L\\0', '\\uFF2C'].map((type) =>"
                       "    write([segment('M', 0, 0), segment(type, 1, 2), segment('L', 3, 4)]))"
                       "    .every((d) => d === 'M 0 0')",
                       "true"},
        ExpressionCase{"TooManyValues", "write([segment('M', 0, 0), segment('L', 1, 2, 3, 4)])",
                       "M 0 0"},
        ExpressionCase{"TooFewValues", "write([segment('M', 0, 0), segment('L', 1)])", "M 0 0"},
        ExpressionCase{"ClosepathWithValues", "write([segment('M', 0, 0), segment('Z', 1)])",
                       "M 0 0"},
        ExpressionCase{"NotFinite",
                       "[NaN, Infinity, -Infinity, 1e39, 'a'].map((value) =>"
                       "    write([segment('M', 0, 0), segment('L', 1, value)]))"
                       "    .every((d) => d === 'M 0 0')",
                       "true"},
        ExpressionCase{"ArcFlags",
                       "[-1, 0.5, 2, NaN].map((flag) =>"
                       "    write([segment('M', 0, 0), segment('A', 5, 5, 0, flag, 1, 10, 0)]) +"
                       "    write([segment('M', 0, 0), segment('a', 5, 5, 0, 1, flag, 10, 0)]))"
                       "    .every((d) => d === 'M 0 0M 0 0')",
                       "true"},
        ExpressionCase{"ArcFlagsAreFloats",
                       "write([segment('M', 0, 0),"
                       "       segment('A', 5, 5, 0, 1.00000001, 1e-46, 10, 0)])",
                       "M 0 0 A 5 5 0 1 0 10 0"},
        ExpressionCase{"FirstIsNoMoveto", "write([segment('L', 1, 1), segment('M', 2, 2)])",
                       "null"},
        ExpressionCase{"FirstIsInvalid", "write([segment('M', 1), segment('M', 2, 2)])", "null"}),
    CaseName);

class PathDataLimitTest : public DomBindingsTest {
protected:
  /// Run \p code with limits for the memory and the number of time checks.
  std::optional<ScriptError> runWithLimits(std::size_t memoryBytes, std::uint64_t timeChecks,
                                           std::string_view code) {
    ScriptOptions options = TestOptions();
    options.limits.memoryBytes = memoryBytes;
    options.limits.timeChecks = timeChecks;
    load(kDocument, std::move(options));
    EXPECT_THAT(run(kFunctions), Eq(std::nullopt));
    return run(code);
  }
};

TEST_F(PathDataLimitTest, EndlessSegments) {
  EXPECT_THAT(runWithLimits(1024 * 1024, 100'000'000,
                            "byId('p').setPathData((function*() {"
                            "  for (;;) yield segment('M', 0.123456789, 0.123456789); })())"),
              IsError(ScriptErrorType::MemoryLimit));
  EXPECT_THAT(document->getElementById("p")->getAttribute("d"),
              testing::Optional(Eq(RcString("m 10 20 h 10 a 5 5 0 0 1 10 0 z"))));
}

/// No code of a script runs in this loop, so the engine alone does not check the time.
TEST_F(PathDataLimitTest, EndlessValuesWithoutScriptCode) {
  EXPECT_THAT(runWithLimits(16 * 1024 * 1024, 1000,
                            "const values = {next: Object.prototype.valueOf, done: false, value: 1,"
                            "                [Symbol.iterator]: Object.prototype.valueOf};"
                            "byId('p').setPathData([{type: 'M', values}])"),
              IsError(ScriptErrorType::TimeLimit));
}

/// The text of all running calls counts together. Each one has about 350 KB.
TEST_F(PathDataLimitTest, CallsInsideOfCalls) {
  EXPECT_THAT(runWithLimits(1024 * 1024, 1'000'000,
                            "const curve = segment('C', ...Array(6).fill(0.1234567890123456));"
                            "const curves = Array(3000).fill(curve);"
                            "function nest(depth) {"
                            "  create().setPathData([segment('M', 0, 0), ...curves,"
                            "    {get type() { if (depth > 0) nest(depth - 1); return 'Z'; },"
                            "     values: []}]);"
                            "}"
                            "nest(4)"),
              IsError(ScriptErrorType::MemoryLimit));
}

TEST_F(PathDataLimitTest, ManySegmentsToRead) {
  EXPECT_THAT(runWithLimits(1024 * 1024, 1'000'000,
                            "byId('p').setAttribute('d', 'M 0 0' + 'h1'.repeat(50000));"
                            "byId('p').getPathData()"),
              IsError(ScriptErrorType::MemoryLimit));
}

}  // namespace
}  // namespace donner::script
