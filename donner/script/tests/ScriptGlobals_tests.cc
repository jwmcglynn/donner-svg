#include <gtest/gtest.h>

#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include "donner/base/tests/Runfiles.h"
#include "donner/script/tests/DomBindingsTestUtils.h"
#include "donner/svg/SVGElement.h"

namespace donner::script {
namespace {

using ScriptGlobalsTest = DomBindingsTest;

/// Writes the path of each object that can be reached through properties and prototypes, and below
/// it the names of its properties, to the element `out`. Each name has its own line, so that git
/// can merge changes that add different names.
constexpr std::string_view kWalk = R"(
  const roots = [['global', globalThis]];
  // Objects that no property of the global object leads to.
  const out = document.getElementById('out');
  roots.push(['element', out], ['classList', out.classList], ['style', out.style],
             ['event', new Event('a')], ['arrayIterator', [][Symbol.iterator]()],
             ['mapIterator', new Map()[Symbol.iterator]()], ['setIterator', new Set().values()],
             ['stringIterator', ''[Symbol.iterator]()], ['regExpIterator', 'a'.matchAll(/a/g)],
             ['generator', (function* () {})()], ['asyncFunction', async () => {}],
             ['asyncGenerator', (async function* () {})()]);
  Error.prepareStackTrace = (error, sites) => sites;
  roots.push(['callSite', new Error().stack[0]]);
  Error.prepareStackTrace = undefined;
  const own = new Set(['roots', 'out', 'own', 'seen', 'lines', 'text']);
  const seen = new Set();
  const lines = [];
  while (roots.length > 0) {
    const [path, object] = roots.shift();
    if (seen.has(object)) continue;
    seen.add(object);
    const names = Reflect.ownKeys(object).filter(key => object !== globalThis || !own.has(key));
    lines.push([path + ':', ...names.map(String).sort()].join('\n  '));
    const add = (name, value) => {
      if (value !== null && (typeof value === 'object' || typeof value === 'function')) {
        roots.push([path + '.' + name, value]);
      }
    };
    for (const name of names) {
      const property = Reflect.getOwnPropertyDescriptor(object, name);
      add(String(name), property.value);
      add('get ' + String(name), property.get);
      add('set ' + String(name), property.set);
    }
    add('[[Prototype]]', Reflect.getPrototypeOf(object));
  }
  // The properties `length`, `name` and `prototype` of functions are not listed.
  out.textContent = lines.filter(line => !/:\n  length\n  name(\n  prototype)?$/.test(line))
      .join('\n') + '\n';
)";

/// Any function that scripts get, for example with a new version of the engine, has to be added to
/// the list on purpose. The functions must not give access to files, the network or other programs.
TEST_F(ScriptGlobalsTest, ScriptsReachOnlyTheFunctionsInTheList) {
  load(R"(<text id="out" class="a" style="fill: red"/>)");
  EXPECT_EQ(run(kWalk), std::nullopt);
  const std::string actual(document->getElementById("out")->textContent());
  std::ifstream file(Runfiles::instance().Rlocation("donner/script/tests/script_globals.txt"));
  ASSERT_TRUE(file.is_open());
  std::ostringstream expected;
  expected << file.rdbuf();
  EXPECT_EQ(actual, expected.str()) << "The new contents of script_globals.txt:\n"
                                    << actual << "End of the new contents";
}

}  // namespace
}  // namespace donner::script
