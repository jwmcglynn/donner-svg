/// @file
/// Parses SVG documents with scripts that call without end, in WebAssembly.
///
/// The browser has its own stack for calls, which the script engine cannot measure. If a script
/// overflows it, the browser stops the module inside a function of Donner. This program prints the
/// name of each script before it runs, and then the error that the engine reported. So the last
/// name shows a script that did so. At the end, it prints how deep scripts can call and nest.
/// `script_call_stack_test.py` runs it with much less stack than browsers have.
///
/// Usage: script_call_stack_module [SHARD SHARDS [FACTOR [NAME...]]]. Runs every SHARDS-th script
/// from number SHARD, or only those with a NAME, and allows them FACTOR times the normal stack.
/// Some names mean something else: `depth` prints how deep scripts can go, `deep:SHAPE` goes too
/// deep in one way and prints the error that ended it, `warm:RUNS` first lets the browser compile
/// the functions that scripts use, or with `warm:RUNS:SHAPE` only those for one way, `repeat` goes
/// too deep several times in one document, and `listenerErrors` runs the script `listenerError`
/// from every depth up to the limit. If the stack of Node overflows in `deep`, the program prints
/// how many functions were active and what the engine counted. Browsers run it too, see
/// `donner/editor/wasm/tests/script-call-stack.spec.ts`.

#include <emscripten/em_asm.h>
#include <emscripten/emscripten.h>
#include <emscripten/stack.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "donner/base/PackagedResource.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/script/QuickJsCallStack.h"
#include "donner/script/tests/wasm/EndlessScriptLimits.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "embed_resources/ScriptCallStackFont.h"

namespace {

struct Case {
  std::string_view name;
  std::string_view script;
};

/// Known ways to make functions of the engine or of Donner call each other, or use much stack.
constexpr auto kCases = std::to_array<Case>({
    // Calls.
    {"function", "function f() { f(); } f()"},
    {"arguments", "function f(a, b, c, d) { let x = a; return f(1, 2, 3, 4) + x; } f()"},
    {"method", "const o = { f() { return this.f(); } }; o.f()"},
    {"apply", "function f() { f.apply(null, [1]); } f()"},
    {"call", "function f() { f.call(null); } f()"},
    {"bind", "let g; function f() { g(); } g = f.bind(null); f()"},
    {"bindChain", "let g = () => 1; for (let i = 0; i < 1200; i++) g = g.bind(null); g()"},
    {"bindInstanceof",
     "let g = Object.setPrototypeOf(function() {}, null);"
     "for (let i = 0; i < 1200; i++) g = Function.prototype.bind.call(g); ({}) instanceof g"},
    {"bindArguments",
     "const a = Array(65535).fill(1); Function.prototype.bind.apply(() => 1, a).apply(null, a)"},
    {"locals",
     "eval('(() => { let ' + Array.from({ length: 17000 }, (v, i) => 'v' + i).join() + '; })()')"},
    {"constructor", "class A { constructor() { new A(); } } new A()"},
    {"reflect", "function f() { Reflect.apply(f, null, []); } f()"},
    {"getter", "const o = { get x() { return this.x; } }; o.x"},
    {"setter", "const o = { set x(v) { this.x = v; } }; o.x = 1"},
    {"toString", "const o = { toString() { return '' + o; } }; '' + o"},
    {"valueOf", "const o = { valueOf() { return +o; } }; +o"},
    {"hasInstance",
     "const o = { [Symbol.hasInstance]() { return 1 instanceof o; } }; 1 instanceof o"},
    {"spread", "const o = { get x() { return { ...o }; } }; ({ ...o })"},
    {"assign", "const o = { get x() { return Object.assign({}, o); } }; Object.assign({}, o)"},
    {"iterator", "const o = { [Symbol.iterator]() { return [...o]; } }; [...o]"},
    {"iteratorChain",
     "let i = [1].values(); for (let n = 0; n < 1200; n++) i = i.map((x) => x); i.next()"},
    {"yield", "function* g() { yield* g(); } g().next()"},
    {"async", "async function f() { await f(); } f().catch((e) => { throw e; })"},
    {"finally", "function f() { try { f(); } finally { let x = 1; } } f()"},
    // Functions of the language that call a function of the script.
    {"forEach", "function f() { [1].forEach(f); } f()"},
    {"map", "function f() { return [1].map(f); } f()"},
    {"sort", "function f() { [2, 1].sort(f); return 0; } f()"},
    {"reduce", "function f() { [1, 2].reduce(f); } f()"},
    {"from", "function f() { Array.from([1], f); } f()"},
    {"replace", "function f() { 'a'.replace(/a/, f); } f()"},
    {"toJSON", "const o = { toJSON() { return JSON.stringify(o); } }; JSON.stringify(o)"},
    // Nested data.
    {"flat", "let a = []; for (let i = 0; i < 9999; i++) a = [a]; a.flat(Infinity)"},
    {"join", "let a = []; for (let i = 0; i < 9999; i++) a = [a]; String(a)"},
    {"stringify", "let a = []; for (let i = 0; i < 9999; i++) a = [a]; JSON.stringify(a)"},
    {"stringifyReplacer",
     "let a = []; for (let i = 0; i < 9999; i++) a = [a]; JSON.stringify(a, (k, v) => v)"},
    {"parseArray", "JSON.parse('['.repeat(9999) + ']'.repeat(9999))"},
    {"parseObject", R"(JSON.parse('{"a":'.repeat(9999) + '1' + '}'.repeat(9999)))"},
    {"reviver", "JSON.parse('['.repeat(999) + ']'.repeat(999), (k, v) => v)"},
    // Nested code.
    {"codeCode", "const s = 'eval(s)'; (0, eval)(s)"},
    {"codeFunction", "globalThis.f = () => new Function('f()')(); f()"},
    {"codeParentheses", "eval('('.repeat(9999) + '1' + ')'.repeat(9999))"},
    {"codeArrays", "eval('['.repeat(9999) + ']'.repeat(9999))"},
    {"codeObjects", "eval('(' + '{a:'.repeat(9999) + '1' + '}'.repeat(9999) + ')')"},
    {"codeBlocks", "eval('{'.repeat(9999) + '}'.repeat(9999))"},
    {"codeStatements", "eval('if(1)'.repeat(9999) + ';')"},
    {"codeOperators", "eval('!'.repeat(9999) + '1')"},
    {"codePowers", "eval('1**'.repeat(9999) + '1')"},
    {"codeAssignments", "eval('var a;' + 'a='.repeat(9999) + '1')"},
    {"codeConditions", "eval('1?1:'.repeat(9999) + '1')"},
    {"codeArrows", "eval('a=>'.repeat(9999) + '1')"},
    {"codeFunctions", "eval('function f(){'.repeat(9999) + '}'.repeat(9999))"},
    {"codeClasses", "eval('(' + 'class{x='.repeat(9999) + '1' + '}'.repeat(9999) + ')')"},
    {"codeTemplates", "eval('`${'.repeat(9999) + '1' + '}`'.repeat(9999))"},
    {"codeCalls", "eval('var f;' + 'f('.repeat(9999) + '1' + ')'.repeat(9999))"},
    {"regexGroups", "new RegExp('(?:'.repeat(9999) + ')'.repeat(9999))"},
    {"regexAssertions", "new RegExp('(?='.repeat(9999) + ')'.repeat(9999))"},
    {"regexClasses", "new RegExp('['.repeat(9999) + 'a' + ']'.repeat(9999), 'v')"},
    // Functions of Donner that call a function of the script.
    {"listener",
     "const r = document.documentElement;"
     "r.addEventListener('click', () => r.dispatchEvent(new Event('click')));"
     "r.dispatchEvent(new Event('click'))"},
    {"handleEvent",
     "const r = document.documentElement;"
     "r.addEventListener('a', { get handleEvent() { r.dispatchEvent(new Event('a')); } });"
     "r.dispatchEvent(new Event('a'))"},
    {"eventAttribute",
     "const r = document.documentElement;"
     "r.setAttribute('onclick', 'this.dispatchEvent(new Event(\"click\"))');"
     "r.dispatchEvent(new Event('click'))"},
    {"nestedTargets",
     "const g = document.getElementById('g');"
     "document.addEventListener('a', () => g.dispatchEvent(new Event('a', { bubbles: true })));"
     "g.dispatchEvent(new Event('a', { bubbles: true }))"},
    {"focus",
     "const r = document.documentElement, p = document.createElementNS(r.namespaceURI, 'path');"
     "p.setAttribute('d', 'M0 0H9V9H0Z'); p.setAttribute('tabindex', '0'); r.appendChild(p);"
     "r.addEventListener('focus', () => p.focus());"
     "p.addEventListener('focus', () => r.focus());"
     "r.focus()"},
    // Donner sends this event only when it takes the focus from an element, which needs more of its
    // functions than giving it. No element has the focus then, so each listener first gives it to
    // the other element.
    {"blur",
     "const r = document.documentElement, p = document.createElementNS(r.namespaceURI, 'path');"
     "p.setAttribute('d', 'M0 0H9V9H0Z'); p.setAttribute('tabindex', '0'); r.appendChild(p);"
     "r.addEventListener('blur', () => { p.focus(); r.focus(); });"
     "p.addEventListener('blur', () => { r.focus(); p.focus(); });"
     "r.focus(); p.focus()"},
    {"listenerError",
     "const r = document.documentElement, send = () => r.dispatchEvent(new Event('a'));"
     "let error;"
     "r.addEventListener('a', () => {"
     "  throw { toString() { try { send(); } catch (e) { error = error ?? e; } return ''; } };"
     "});"
     "send(); throw error"},
    {"attributeName",
     "const o = { toString() { return document.documentElement.getAttribute(o); } }; '' + o"},
    {"attributeValue",
     "const o = { toString() { document.documentElement.setAttribute('id', o); return ''; } };"
     "'' + o"},
    {"text", "const o = { toString() { document.getElementById('g').textContent = o; } }; '' + o"},
    {"style", "const o = { toString() { document.documentElement.style.fill = o; } }; '' + o"},
    {"selector", "const o = { toString() { return document.querySelector(o); } }; '' + o"},
    {"className",
     "const o = { toString() { document.documentElement.classList.add(o); } }; '' + o"},
    {"insertRule",
     "const s = document.createElementNS('http://www.w3.org/2000/svg', 'style');"
     "document.documentElement.appendChild(s);"
     "const o = { toString() { s.sheet.insertRule(o); return ''; } }; '' + o"},
    {"deleteRule",
     "const s = document.createElementNS('http://www.w3.org/2000/svg', 'style');"
     "document.documentElement.appendChild(s);"
     "const o = { valueOf() { s.sheet.deleteRule(o); return 0; } }; +o"},
    {"ruleItem",
     "const s = document.createElementNS('http://www.w3.org/2000/svg', 'style');"
     "document.documentElement.appendChild(s);"
     "const o = { valueOf() { s.sheet.cssRules.item(o); return 0; } }; +o"},
    {"intersectionList",
     "const r = document.documentElement;"
     "const o = { get x() { return r.getIntersectionList(o, null).length; },"
     "  y: 0, width: 1, height: 1 };"
     "o.x"},
    // Functions of Donner that need much stack themselves, called when little is left. With `??=`,
    // only the first call that succeeds counts, which has the least stack left: later ones would
    // find the results of the first, or take long.
    {"deepSelector",
     "const s = ':is('.repeat(60) + '*' + ')'.repeat(60);"
     "let found;"
     "function f() { try { f(); } catch (e) { found = found ?? document.querySelector(s); throw e; "
     "} }"
     "f()"},
    {"deepStyle",
     "const s = 'width:' + 'calc('.repeat(60) + '1px' + ')'.repeat(60), r = "
     "document.documentElement;"
     "function f() { try { f(); } catch (e) { r.setAttribute('style', s); throw e; } } f()"},
    {"deepSupports",
     "const s = '('.repeat(60) + 'fill: red' + ')'.repeat(60);"
     "let found;"
     "function f() { try { f(); } catch (e) { found = found ?? CSS.supports(s); throw e; } }"
     "try { f(); } catch (e) { if (!found) throw 'not supported'; throw e; }"},
    {"deepBox", R"(
        let p = document.getElementById('g');
        const add = (name) => p.appendChild(document.createElementNS(p.namespaceURI, name));
        for (let i = 0; i < 240; i++) p = add('g');
        add('text').textContent = 'a';
        const g = document.getElementById('g');
        let box;
        function f() { try { f(); } catch (e) { box ??= g.getBBox({ clipped: true }); throw e; } }
        try { f(); } catch (e) { if (!(box?.height > 0)) throw 'no box'; throw e; })"},
    {"deepHit", R"(
        let p = document.getElementById('g');
        const add = (name) => p.appendChild(document.createElementNS(p.namespaceURI, name));
        for (let i = 0; i < 240; i++) p = add('g');
        add('path').setAttribute('d', 'M0 0H9V9H0Z');
        let hit;
        function f() {
          try { f(); } catch (e) { hit ??= [document.elementFromPoint(5, 5)]; throw e; }
        }
        try { f(); } catch (e) { if (hit?.[0]?.localName !== 'path') throw 'no hit'; throw e; })"},
    // `setPathData()` reads a sequence of objects, and each step can call the script: the iterator,
    // the members of a segment, and the conversion of their values.
    {"pathIterator",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "const o = { [Symbol.iterator]() { p.setPathData(o); return [].values(); } };"
     "p.setPathData(o)"},
    {"pathNext",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "const o = { [Symbol.iterator]() { return this; },"
     "  next() { p.setPathData(o); return { done: true }; } };"
     "p.setPathData(o)"},
    {"pathType",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "const s = { get type() { p.setPathData([s]); return 'Z'; }, values: [] };"
     "p.setPathData([s])"},
    {"pathValue",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "const o = { valueOf() { p.setPathData([{ type: 'M', values: [o, 0] }]); return 0; } }; +o"},
    {"pathSettings",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "const o = { get normalize() { p.getPathData(o); return true; } }; p.getPathData(o)"},
    {"supports", "const o = { toString() { CSS.supports(o); return ''; } }; '' + o"},
    {"supportsValue",
     "const o = { toString() { CSS.supports('fill', o); return 'red'; } }; '' + o"},
    {"url", "const o = { toString() { return new URL(o, 'http://a').href; } }; '' + o"},
    {"eventOptions",
     "const o = { get bubbles() { return new Event('a', o).bubbles; } }; new Event('a', o)"},
});

/// A way to call or nest, whose depth is measured.
struct Shape {
  std::string_view name;
  /// Defines a function `run` that goes as deep as its argument. If `left` exists, it is what is
  /// missing after a run that did not get that deep.
  std::string_view script;
};

constexpr auto kShapes = std::to_array<Shape>({
    {"function",
     "let left = 0; function f() { if (left-- > 0) f(); }"
     "const run = (depth) => { left = depth; f(); };"},
    {"json", "const run = (depth) => JSON.parse('['.repeat(depth) + ']'.repeat(depth));"},
    {"parentheses", "const run = (depth) => eval('('.repeat(depth) + '1' + ')'.repeat(depth));"},
    // Bundled scripts nest function expressions that they call at once.
    {"functions",
     "const run = (depth) => eval('(function(){'.repeat(depth) + '})()'.repeat(depth));"},
    {"attribute",
     "let left = 0; const o = { toString() {"
     "  return left-- > 0 ? document.documentElement.getAttribute(o) : 'id'; } };"
     "const run = (depth) => { left = depth; '' + o; };"},
    // The value of the property is text that the script makes, and it sets the property again.
    {"setter",
     "let left = 0; const o = { toString() {"
     "  if (left-- > 0) document.documentElement.style.fill = o; return 'red'; } };"
     "const run = (depth) => { left = depth; '' + o; };"},
    // Each level converts a value of a segment, inside of the iterator for the values.
    {"pathData",
     "const p = document.createElementNS(document.documentElement.namespaceURI, 'path');"
     "let left = 0; const o = { valueOf() {"
     "  if (left-- > 0) p.setPathData([{ type: 'M', values: [o, 0] }]); return 0; } };"
     "const run = (depth) => { left = depth; +o; };"},
    {"events",
     "let left = 0; const r = document.documentElement;"
     "r.addEventListener('a', () => { if (left-- > 0) r.dispatchEvent(new Event('a')); });"
     "const run = (depth) => { left = depth; r.dispatchEvent(new Event('a')); };"},
    // As the script of this name above. Each level is a listener for `blur`.
    {"blur",
     "const r = document.documentElement, p = document.createElementNS(r.namespaceURI, 'path');"
     "p.setAttribute('d', 'M0 0H9V9H0Z'); p.setAttribute('tabindex', '0'); r.appendChild(p);"
     "let left = 0;"
     "const add = (from, to) => from.addEventListener('blur', () => {"
     "  if (left-- > 0) { to.focus(); from.focus(); }"
     "});"
     "add(r, p); add(p, r);"
     "const run = (depth) => { left = 0; r.focus(); left = depth; p.focus(); };"},
});

/// More than any limit here allows.
constexpr std::string_view kTooDeep = "9999";

/// Finds how deep `run` can go, and stores it in an attribute of the document.
constexpr std::string_view kFindDepth = R"(
    const deepest = () => {
      if (typeof left === 'number') {
        try { run(9999); } catch (e) {}
        return 9999 - Math.max(left, 0);
      }
      let good = 0, bad = 9999;
      while (bad - good > 1) {
        const middle = (good + bad) >> 1;
        try { run(middle); good = middle; } catch (e) { bad = middle; }
      }
      return good;
    };
    document.documentElement.setAttribute('class', String(deepest()));)";

/// Goes too deep in two ways through Donner, each three times, and catches the errors. Stores the
/// name of each error and how deep the run got in an attribute of the document.
constexpr std::string_view kRepeat = R"(
    const r = document.documentElement, found = [];
    let left, error;
    r.addEventListener('a', () => {
      if (left-- > 0) try { r.dispatchEvent(new Event('a')); } catch (e) { error = e; }
    });
    const o = { toString() { return left-- > 0 ? r.getAttribute(o) : 'id'; } };
    const deepest = (run) => {
      left = 9999; error = undefined;
      try { run(); } catch (e) { error = e; }
      found.push(`${error?.name}:${9999 - left}`);
    };
    for (let i = 0; i < 3; ++i) {
      deepest(() => r.dispatchEvent(new Event('a')));
      deepest(() => '' + o);
    }
    r.setAttribute('class', found.join());)";

/// The script `listenerError`, inside of \c calls calls of a function. Stores the error that the
/// script caught in an attribute of the document.
constexpr std::string_view kListenerError = R"(
    const r = document.documentElement, send = () => r.dispatchEvent(new Event('a'));
    let error;
    r.addEventListener('a', () => {
      throw { toString() { try { send(); } catch (e) { error ??= e; } return ''; } };
    });
    const start = (left) => { if (left > 0) start(left - 1); else send(); };
    try { start(calls); } catch (e) { error ??= e; }
    r.setAttribute('class', String(error));)";

/// Runs without end inside of a few listeners, so a limit ends the script there.
constexpr std::string_view kEndlessTime = R"(
    const r = document.documentElement;
    let left = 3;
    r.addEventListener('a', () => {
      if (--left > 0) r.dispatchEvent(new Event('a'));
      for (;;) {}
    });
    r.dispatchEvent(new Event('a'));)";
constexpr std::string_view kEndlessMemory = R"(
    const r = document.documentElement;
    let left = 3;
    r.addEventListener('a', () => {
      if (--left > 0) r.dispatchEvent(new Event('a'));
      for (const a = [];;) a.push(new Array(1000).fill(0));
    });
    r.dispatchEvent(new Event('a'));)";

/// Limits of the module's scripts. Their stack limit is \p factor times the normal one.
donner::script::ScriptLimits LimitsWithStack(std::size_t factor) {
  donner::script::ScriptLimits limits = donner::script::EndlessScriptLimits();
  limits.stackBytes *= factor;
  return limits;
}

/// Parses a document that contains a group and some scripts.
donner::ParseResult<donner::svg::SVGDocument> ParseWithScripts(
    std::string_view scripts, const donner::script::ScriptLimits& limits,
    donner::ParseWarningSink& warnings) {
  donner::svg::parser::SVGParser::Options options;
  options.scriptLimits = limits;
  return donner::svg::parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/>)" + std::string(scripts) + "</svg>",
      warnings, options);
}

/// Runs \p script and returns the class of the document. \p warnings gets the errors that the
/// script did not catch.
std::string RunScript(std::string_view script, const donner::script::ScriptLimits& limits,
                      donner::ParseWarningSink& warnings) {
  auto document = ParseWithScripts("<script><![CDATA[" + std::string(script) + "]]></script>",
                                   limits, warnings);
  if (!document.hasResult()) {
    return "";
  }
  const auto value = document.result().svgElement().getAttribute("class");
  return value ? std::string(value->str()) : "";
}

/// Runs the script of \p shape and then \p script, and returns the class of the document.
std::string RunShape(const Shape& shape, std::string_view script, std::size_t factor) {
  donner::ParseWarningSink warnings;
  return RunScript(std::string(shape.script) + std::string(script), LimitsWithStack(factor),
                   warnings);
}

/// Prints how deep scripts get when they go too deep again and again, before and after other
/// scripts that a limit ends inside of listeners. Also prints how many stack errors were reported
/// instead of thrown, and what the engine still counts after each.
void PrintRepeats() {
  std::printf("RUN repeat\n");
  std::fflush(stdout);
  const donner::script::ScriptLimits limits = LimitsWithStack(1);
  donner::script::ScriptLimits noTime = limits;
  noTime.timeChecks = 100;
  donner::script::ScriptLimits noMemory = limits;
  noMemory.memoryBytes = 4 * 1024 * 1024;
  for (const auto& [script, scriptLimits] :
       {std::pair(kRepeat, limits), std::pair(kEndlessTime, noTime),
        std::pair(kEndlessMemory, noMemory), std::pair(kRepeat, limits)}) {
    donner::ParseWarningSink warnings;
    const std::string depths = RunScript(script, scriptLimits, warnings);
    const auto reported = std::ranges::count_if(warnings.warnings(), [](const auto& warning) {
      return std::string_view(warning.reason).find("call stack size exceeded") !=
             std::string_view::npos;
    });
    std::printf("REPEAT counted=%d reported=%d depths=%s\n", donner_quickjs_call_bytes,
                static_cast<int>(reported), depths.c_str());
  }
  std::fflush(stdout);
}

/// Runs \ref kListenerError from each depth until it has no stack left to send the first event.
/// Prints what the script caught and what was reported, in this order. So the limit is reached at
/// many places of the script.
void PrintListenerErrors(std::size_t factor) {
  std::printf("RUN listenerErrors\n");
  std::fflush(stdout);
  constexpr int kMostCalls = 1000;
  bool sent = true;
  for (int calls = 0; sent && calls < kMostCalls; ++calls) {
    donner::ParseWarningSink warnings;
    const std::string caught =
        RunScript("const calls = " + std::to_string(calls) + ";" + std::string(kListenerError),
                  LimitsWithStack(factor), warnings);
    std::ostringstream reports;
    for (const donner::ParseDiagnostic& warning : warnings.warnings()) {
      reports << '[' << warning.reason << ']';
    }
    std::printf("START calls=%d caught=%s reports=%s\n", calls, caught.c_str(),
                reports.str().c_str());
    sent = warnings.hasWarnings();
  }
  std::fflush(stdout);
}

/// Prints how deep each shape can go, and the limit of the stack in bytes.
void PrintDepth(std::size_t factor) {
  std::printf("RUN depth\n");
  std::fflush(stdout);
  std::string depths;
  for (const Shape& shape : kShapes) {
    depths += " " + std::string(shape.name) + "=" + RunShape(shape, kFindDepth, factor);
  }
  std::printf("DEPTH bytes=%zu%s\n", donner::script::ScriptLimits().stackBytes * factor,
              depths.c_str());
  std::fflush(stdout);
}

/// Runs each shape several times without going deep, and then waits for the browser, which compiles
/// functions that run often on other threads. \p argument is the number of runs. A colon and the
/// name of a shape can follow, which then is the only one.
void WarmUp(std::string_view argument) {
  std::printf("RUN warm\n");
  std::fflush(stdout);
  const std::size_t colon = argument.find(':');
  const std::string runsText(argument.substr(0, colon));
  const std::size_t runs = std::strtoul(runsText.c_str(), nullptr, 10);
  for (const Shape& shape : kShapes) {
    if (colon == std::string_view::npos || shape.name == argument.substr(colon + 1)) {
      RunShape(shape, "for (let i = 0; i < " + runsText + "; i++) run(3);", 1);
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(runs < 1000 ? 500 : 3000));
}

/// When the stack of Node overflows, print how many functions of the module are active and what the
/// engine counts as its stack. The browser test reads the second value itself.
void PrintWhenStopped() {
  // clang-format off
  EM_ASM({
    if (typeof process !== "object") return;
    process.once("uncaughtException", function(error) {
      const functions = String(error.stack).split("wasm-function[").length - 1;
      const counted = Module["_script_call_stack_used_bytes"]();
      console.log(error.name + " functions=" + functions + " counted=" + counted);
      process.exit(1);
    });
  });
  // clang-format on
}

/// The reasons of \p warnings, each after a space.
std::string Reasons(const donner::ParseWarningSink& warnings) {
  std::ostringstream reasons;
  for (const donner::ParseDiagnostic& warning : warnings.warnings()) {
    reasons << ' ' << warning.reason;
  }
  return reasons.str();
}

/// Goes too deep in one way. If that does not stop the module, prints the error that ended it.
void GoTooDeep(const Shape& shape, std::size_t factor) {
  PrintWhenStopped();
  donner::ParseWarningSink warnings;
  RunScript(std::string(shape.script) + "run(" + std::string(kTooDeep) + ");",
            LimitsWithStack(factor), warnings);
  std::printf("DEEP errors=%s\n", Reasons(warnings).c_str());
  std::fflush(stdout);
}

/// Runs one script and prints what became of it.
void RunCase(const Case& test, std::size_t factor) {
  std::printf("RUN %.*s\n", static_cast<int>(test.name.size()), test.name.data());
  std::fflush(stdout);
  // The second script shows that the document still works.
  const std::string scripts =
      "<script><![CDATA[" + std::string(test.script) +
      "]]></script><script>document.documentElement.setAttribute('width', '7')</script>";
  donner::ParseWarningSink warnings;
  const auto start = std::chrono::steady_clock::now();
  auto document = ParseWithScripts(scripts, LimitsWithStack(factor), warnings);
  const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);
  const bool works =
      document.hasResult() && document.result().svgElement().getAttribute("width") == "7";
  std::printf("CASE %.*s ms=%d works=%d errors=%s\n", static_cast<int>(test.name.size()),
              test.name.data(), static_cast<int>(time.count()), works, Reasons(warnings).c_str());
  std::fflush(stdout);
}

/// Give Donner its fallback font. A WebAssembly module does not contain it, and without a font,
/// text has no size.
bool InstallFont() {
  for (const donner::PackagedResource* resource : donner::PackagedResources()) {
    if (std::string_view(resource->group) == "fallback-font") {
      return donner::GetPackagedResourceSession()->install(*resource,
                                                           donner::embedded::kScriptCallStackFont);
    }
  }
  return false;
}

/// Runs what an argument names. Returns whether it was a script of \ref kCases.
bool RunNamed(std::string_view name, std::size_t factor) {
  constexpr std::string_view kWarm = "warm:";
  constexpr std::string_view kDeep = "deep:";
  if (name == "depth") {
    PrintDepth(factor);
  } else if (name == "repeat") {
    PrintRepeats();
  } else if (name == "listenerErrors") {
    PrintListenerErrors(factor);
  } else if (name.starts_with(kWarm)) {
    WarmUp(name.substr(kWarm.size()));
  } else if (name.starts_with(kDeep)) {
    const auto shape = std::ranges::find(kShapes, name.substr(kDeep.size()), &Shape::name);
    if (shape != kShapes.end()) {
      GoTooDeep(*shape, factor);
    }
  } else if (const auto test = std::ranges::find(kCases, name, &Case::name); test != kCases.end()) {
    RunCase(*test, factor);
    return true;
  }
  return false;
}

/// Returns the number at \p index of the arguments, or \p fallback if there are fewer.
std::size_t NumberArgument(std::span<char*> args, std::size_t index, std::size_t fallback) {
  return index < args.size() ? std::strtoul(args[index], nullptr, 10) : fallback;
}

}  // namespace

/// What the engine counts as its stack, and what the program used before. After the browser stopped
/// the module, this is the value at that moment, because no function returned.
extern "C" EMSCRIPTEN_KEEPALIVE int script_call_stack_used_bytes() {
  return donner_quickjs_call_bytes +
         static_cast<int>(emscripten_stack_get_base() - emscripten_stack_get_current());
}

int main(int argc, char** argv) {
  if (!InstallFont()) {
    std::printf("The font does not fit the one that Donner expects\n");
    return 1;
  }
  const std::span<char*> args(argv, static_cast<std::size_t>(argc));
  const std::size_t shard = NumberArgument(args, 1, 0);
  const std::size_t shards = NumberArgument(args, 2, 1);
  const std::size_t factor = NumberArgument(args, 3, 1);
  std::size_t count = 0;
  if (args.size() > 4) {
    for (const std::string_view name : args.subspan(4)) {
      count += RunNamed(name, factor);
    }
  } else {
    for (std::size_t i = shard; i < kCases.size(); i += shards, ++count) {
      RunCase(kCases[i], factor);
    }
    PrintDepth(factor);
  }
  std::printf("DONE %zu\n", count);
}
