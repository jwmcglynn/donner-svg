#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/Utils.h"
#include "donner/script/DomBindings.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::script {
namespace {

constexpr std::string_view kDocument =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs><linearGradient id="v0"><stop offset="1"/></linearGradient></defs>
      <style>.c1 rect { fill: url(#v0) } #v2 + * { opacity: 0.5 }</style>
      <g id="v1" class="c1"><rect id="v2" width="9" height="9"/><use id="v3" href="#v2"/></g>
      <text id="v4">text<tspan>more</tspan><![CDATA[a]]><![CDATA[b]]><!-- c -->end</text><script>1</script></svg>)svg";

/// Statements for the elements in the list `v`. `$a` and `$b` stand for variables of the script,
/// `$t` for a text.
constexpr std::array<std::string_view, 75> kStatements = {
    "$a.appendChild($b)",
    "$a.insertBefore($b, $a.firstElementChild)",
    "$a.replaceChild($b, $a.lastElementChild)",
    "$a.removeChild($a.firstElementChild)",
    "$a.remove()",
    "$a = $b.cloneNode(true)",
    "$a = $b.cloneNode()",
    "$a = document.createElementNS(ns, 'g')",
    "$a = document.createElementNS(ns, $t)",
    "$a = $b.parentNode",
    "$a = $b.firstElementChild",
    "$a = $b.nextElementSibling",
    "$a = document.querySelector($t)",
    "$a = document.getElementById($t)",
    "$a = $b.querySelectorAll('*')[1]",
    "$a = document.getElementsByTagName('*')[3]",
    "$a = null",
    "$a.data = $b",
    "$a.data = $b.classList",
    "$a = $b.data",
    "$a.setAttribute($t, $t)",
    "$a.setAttribute('id', $t)",
    "$a.setAttribute('class', $t)",
    "$a.setAttribute('style', $t)",
    "$a.setAttribute('href', '#' + $t)",
    "$a.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', $t)",
    "$a.removeAttribute($t)",
    "$a.textContent = $t",
    "$a.classList.add($t)",
    "$a.classList.toggle($t)",
    "$a.classList.remove($t, $t)",
    "$a.style.setProperty($t, $t)",
    "$a.style.strokeWidth = $t",
    "$a.style.cssText = 'fill: red; ' + $t + ': ' + $t",
    "$a = document.getElementsByClassName($t + ' ' + $t)[0]",
    "$a = $b.getElementsByClassName($t)[0]",
    "$a.contains($b) || $a.setAttributeNS($t, $t, $t)",
    "$a.addEventListener('x', f, {once: $b === $a})",
    "$a.addEventListener('x', { handleEvent(e) { $a = e.target; $b.remove(); } }, true)",
    "$a.removeEventListener('x', f)",
    "$a.dispatchEvent(new CustomEvent('x', {bubbles: true, detail: $b}))",
    "document.addEventListener($t, (e) => { v.event = e; $a.remove(); })",
    "$b.dispatchEvent(v.event)",
    "setTimeout(f, 1, {target: $b})",
    "v.timer = setInterval(() => $a.dispatchEvent(new PointerEvent($t)), 2)",
    "requestAnimationFrame(() => { clearInterval(v.timer); $a = $b.cloneNode(true); })",
    "$a.closest($t).append",
    "$a.setAttribute($t, { toString() { $b.remove(); return $t; } })",
    "$a = document.createElementNS(ns, 'a')",
    "$a.rel = $t + ' ' + $t",
    "$a.relList.replace($t, $t)",
    "$a.data = $b.relList",
    "$a.textContent = $b.data[1]",
    "$a.setAttribute('href', 'http://h/' + $t)",
    "for (const name in $a) $b[name] = $a[name]",
    "$a.host = $t; $a.pathname = $t; $a.hash = $t",
    "v.url = new URL($t, v.url ?? 'http://h/a')",
    "for (const name in v.url) v.url[name] = $t",
    "if ($a.href) $a.href.baseVal = v.url; $b.textContent = URL.parse($t, v.url)",
    "$b.data[1] = $t; $b.data[$t] = $t; delete $b.data[0]",
    "$a.textContent = Object.keys($b.data)",
    "$a.setAttribute('tabindex', '0'); $a.focus()",
    "$a.blur()",
    "$a = document.activeElement",
    "$a.addEventListener('blur', () => { $b.focus(); $a.remove(); }, {once: true})",
    "$a = document.querySelector('style')",
    "$a.data = ($b.sheet ?? document.styleSheets[0]).cssRules[0]",
    "$a.sheet.insertRule($t + ' { ' + $t + ': ' + $t + ' }', $a.sheet.cssRules.length)",
    "document.styleSheets[0].insertRule('@import ' + $t, 0)",
    "document.styleSheets[0].deleteRule(0)",
    "$a.data.style.setProperty($t, $t); $a.textContent = $a.data.cssText",
    "$a.data.selectorText = $t",
    "$a.data = $b.data.parentStyleSheet; $a.data.data = $a",
    "$a.data = $b.data.styleSheet; $a.setAttribute('href', $a.data.href)",
    "$a.sheet.disabled = !$a.sheet.disabled; $a.data = $a.sheet.cssRules",
};

constexpr std::array<std::string_view, 12> kTexts = {
    "v0", "v1", "v2", "c1", "rect", "fill", "transform", "xmlns", "a:b", "", "\\ud800", "url(#v1)",
};

/// Reads values from the input. After its end, all values are zero.
class Input {
public:
  explicit Input(std::string_view bytes) : bytes_(bytes) {}

  bool isAtEnd() const { return bytes_.empty(); }

  std::uint8_t next() {
    if (bytes_.empty()) {
      return 0;
    }
    const auto value = static_cast<std::uint8_t>(bytes_.front());
    bytes_.remove_prefix(1);
    return value;
  }

private:
  std::string_view bytes_;
};

std::string Statement(Input& input) {
  const std::string_view pattern = kStatements[input.next() % kStatements.size()];
  const std::uint8_t variables = input.next();
  std::string result = "try { ";
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    if (pattern[i] != '$') {
      result += pattern[i];
      continue;
    }
    switch (pattern[++i]) {
      case 'a': result += "v[" + std::to_string(variables % 5) + "]"; break;
      case 'b': result += "v[" + std::to_string(variables / 5 % 5) + "]"; break;
      default: result += "'" + std::string(kTexts[input.next() % kTexts.size()]) + "'"; break;
    }
  }
  return result + "; } catch {}\n";
}

/// Count an element and all elements below it.
std::size_t CountTree(const svg::SVGElement& root) {
  std::size_t count = 1;
  for (std::optional<svg::SVGElement> child = root.firstChild(); child;
       child = child->nextSibling()) {
    count += CountTree(*child);
  }
  return count;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  svg::SVGDocument document = svg::parser::SVGParser::ParseSVG(kDocument, warnings).result();

  ScriptOptions options;
  options.limits.runTime = std::chrono::hours(1);
  options.limits.timeChecks = 20'000;
  options.limits.nodes = 200;
  options.limits.listeners = 50;
  options.limits.timers = 50;
  options.limits.writtenBytes = 100'000;
  std::unique_ptr<DomBindings> bindings = DomBindings::Create(document, options);
  UTILS_RELEASE_ASSERT(bindings != nullptr);
  std::ignore = bindings->engine().run(
      {.code = "const ns = document.documentElement.namespaceURI;"
               "const v = [0, 1, 2, 3, 4].map((i) => document.getElementById('v' + i));"
               "const f = (e) => { v[1] = e.target; e.target.textContent = 'f'; };"});

  Input input(std::string_view(reinterpret_cast<const char*>(data), size));
  while (!input.isAtEnd() && !bindings->engine().stopped()) {
    std::string code;
    for (int i = 0; i < 8 && !input.isAtEnd(); ++i) {
      code += Statement(input);
    }
    // Each statement catches its exceptions, so only a statement that is not JavaScript causes one.
    const std::optional<ScriptError> error = bindings->engine().run({.code = code});
    UTILS_RELEASE_ASSERT(!error || error->type != ScriptErrorType::Exception);
    if (input.next() % 4 == 0) {
      bindings->collectRemovedElements();
    }
    std::ignore = bindings->setTime(std::chrono::milliseconds(input.next()));
  }

  bindings.reset();
  // INVARIANT: A script can move the root of the document into another element, which then stays.
  svg::SVGElement top = document.svgElement();
  while (const std::optional<svg::SVGElement> parent = top.parentElement()) {
    top = *parent;
  }
  UTILS_RELEASE_ASSERT(document.elementCount() == CountTree(top));
  return 0;
}

}  // namespace donner::script
