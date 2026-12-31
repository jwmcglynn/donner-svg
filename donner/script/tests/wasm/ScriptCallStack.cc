/// @file
/// Parses SVG documents with scripts that call without end, in WebAssembly.
///
/// The browser has its own stack for calls, which the script engine cannot measure. If a script
/// overflows it, the browser stops the module inside a function of Donner. This program prints one
/// line for each script with the error that the engine reported, so a missing line shows a script
/// that did so. `script_call_stack_test.py` runs it with as little stack as browsers have.
///
/// Usage: script_call_stack_module [SHARD SHARDS]. Runs every SHARDS-th script from number SHARD.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>

#include "donner/base/PackagedResource.h"
#include "donner/base/ParseWarningSink.h"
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
    // Functions of Donner that need much stack themselves, called when little is left. With `??=`,
    // only the first call that succeeds counts, which has the least stack left: later ones would
    // find the results of the first, or take long.
    {"deepSelector",
     "const s = ':is('.repeat(60) + '*' + ')'.repeat(60);"
     "let found;"
     "function f() { try { f(); } catch (e) { found ??= document.querySelector(s); throw e; } }"
     "f()"},
    {"deepStyle",
     "const s = 'width:' + 'calc('.repeat(60) + '1px' + ')'.repeat(60), r = "
     "document.documentElement;"
     "function f() { try { f(); } catch (e) { r.setAttribute('style', s); throw e; } } f()"},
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
    {"url", "const o = { toString() { return new URL(o, 'http://a').href; } }; '' + o"},
    {"eventOptions",
     "const o = { get bubbles() { return new Event('a', o).bubbles; } }; new Event('a', o)"},
});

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

}  // namespace

int main(int argc, char** argv) {
  if (!InstallFont()) {
    std::printf("The font does not fit the one that Donner expects\n");
    return 1;
  }
  const std::size_t shard = argc == 3 ? std::strtoul(argv[1], nullptr, 10) : 0;
  const std::size_t shards = argc == 3 ? std::strtoul(argv[2], nullptr, 10) : 1;
  std::size_t count = 0;
  for (std::size_t i = shard; i < kCases.size(); i += shards, ++count) {
    const Case& test = kCases[i];
    // The second script shows that the document still works.
    const std::string source =
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/><script><![CDATA[)" +
        std::string(test.script) +
        "]]></script><script>document.documentElement.setAttribute('width', '7')</script></svg>";
    donner::svg::parser::SVGParser::Options options;
    options.scriptLimits = donner::script::EndlessScriptLimits();
    donner::ParseWarningSink warnings;
    const auto start = std::chrono::steady_clock::now();
    auto document = donner::svg::parser::SVGParser::ParseSVG(source, warnings, options);
    const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    const bool works =
        document.hasResult() && document.result().svgElement().getAttribute("width") == "7";
    std::ostringstream errors;
    for (const donner::ParseDiagnostic& warning : warnings.warnings()) {
      errors << ' ' << warning.reason;
    }
    std::printf("CASE %.*s ms=%d works=%d errors=%s\n", static_cast<int>(test.name.size()),
                test.name.data(), static_cast<int>(time.count()), works, errors.str().c_str());
    std::fflush(stdout);
  }
  std::printf("DONE %zu\n", count);
}
