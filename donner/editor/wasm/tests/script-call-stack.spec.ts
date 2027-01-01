import { expect, type Page, test } from "@playwright/test";

// Runs the module of //donner/script/tests/wasm:script_call_stack_test in browsers. A browser has
// its own stack for calls, which the script engine can only estimate, and it stops the module if a
// script overflows it. So scripts must also be safe with twice the normal limit.
//
// Preview runs in a worker, and so does the module here. Browsers compile functions that run often,
// and never go back, so each state is measured in a worker of its own. The module is linked with
// Asyncify, as the editor for browsers without JSPI is.
//
// The limit is provisional. The test "measure the depth" goes until the browser stops the module.
// Then the limit can be based on real depths. It and "report larger limits" always fail, so that CI
// prints what they found. The requirements are in the first test. The runs of the other two may end
// their worker, and no other test sees that.
const baseUrl = process.env.DONNER_WASM_BASE_URL || "http://127.0.0.1:8000";
const moduleUrl = `${baseUrl}/script_call_stack_module.js`;

// Names from ScriptCallStack.cc: the scripts of the smoke test, six that call themselves through
// functions of Donner, and two that call functions of Donner that need much stack when little is
// left. The test in Node runs all.
const kScripts = [
  "function",
  "map",
  "replace",
  "codeParentheses",
  "codeClasses",
  "parseArray",
  "regexGroups",
  "attributeName",
  "intersectionList",
  "listener",
  "listenerError",
  "focus",
  "blur",
  "deepBox",
  "deepHit",
];
const kRounds = 5;
// More than scripts must be safe with. The test only reports which of them still end well.
const kLargerFactors = [3, 4];

// Shapes from ScriptCallStack.cc, and what each worker runs before it measures one.
const kShapes = ["function", "json", "parentheses", "functions", "attribute", "events", "blur"];
const kStates = { fresh: [], warm: ["warm:50"], hot: ["warm:5000"] };

type Run = {
  lines: string[];
  /** Why the browser stopped the module, and what the engine counted as its stack then. */
  stopped?: { error: string; usedBytes: number };
};
type Depths = Record<string, number>;

/** Runs scripts of the module in a new worker, with `factor` times the normal limit. */
function runModule(page: Page, factor: number, names: string[]): Promise<Run> {
  return page.evaluate(({ url, args }) =>
    new Promise<Run>((resolve) => {
      const source = `
        const stop = (error) => postMessage({
          error: String(error),
          usedBytes: Module._script_call_stack_used_bytes?.() ?? 0,
        });
        addEventListener("error", (event) => stop(event.message));
        addEventListener("unhandledrejection", (event) => stop(event.reason));
        var Module = {
          arguments: ${JSON.stringify(args)},
          locateFile: (file) => new URL(file, ${JSON.stringify(url)}).href,
          mainScriptUrlOrBlob: ${JSON.stringify(url)},
          print: (line) => postMessage({ line }),
        };
        importScripts(${JSON.stringify(url)});`;
      const blob = URL.createObjectURL(new Blob([source], { type: "text/javascript" }));
      const worker = new Worker(blob);
      const lines: string[] = [];
      const finish = (stopped?: Run["stopped"]) => {
        worker.terminate();
        URL.revokeObjectURL(blob);
        resolve({ lines, stopped });
      };
      worker.onerror = (event) => finish({ error: event.message, usedBytes: 0 });
      worker.onmessage = ({ data }) => {
        if (data.line === undefined) return finish(data);
        lines.push(data.line);
        if (data.line.startsWith("DONE ")) finish();
      };
    }), { url: moduleUrl, args: ["0", "1", String(factor), ...names] });
}

const kStackError = /^CASE .* works=1 errors=.*stack/i;
// This script throws an object that is not an Error, and the report has no other text if too little
// stack is left to call the object's toString(). The test in Node shows when that happens.
const kNoText = /^CASE listenerError .* works=1 errors=.*Unknown error/;

/** Returns what went wrong, or null if the engine ended each of the scripts at its stack limit. */
function problem({ lines, stopped }: Run, runs: number): string | null {
  if (stopped) return `the browser stopped it: ${stopped.error}`;
  const good = lines.filter((line) => kStackError.test(line) || kNoText.test(line));
  return good.length === runs ? null : lines.join("; ");
}

/** Returns how deep scripts can go with `factor` times the normal limit, and the limit in bytes. */
async function readDepths(page: Page, factor: number): Promise<Depths> {
  const { lines, stopped } = await runModule(page, factor, ["depth"]);
  const line = lines.find((text) => text.startsWith("DEPTH "));
  expect(line, `the browser must not stop it: ${stopped?.error}`).toBeDefined();
  return Object.fromEntries(
    [...line!.matchAll(/(\w+)=(\d+)/g)].map(([, name, value]) => [name, Number(value)]),
  );
}

/**
 * Goes too deep in one way with 16 times the normal limit, and returns how deep the browser let it
 * go. The engine counts the same bytes for each level, so two depths that it allows give the rest.
 */
async function measureDepth(
  page: Page,
  before: string[],
  shape: string,
  normal: Depths,
  double: Depths,
): Promise<string> {
  const { stopped } = await runModule(page, 16, [...before, `deep:${shape}`]);
  if (!stopped) return "more than 16 times the limit";
  if (!stopped.usedBytes) return `unknown (${stopped.error})`;
  const bytesPerLevel = (double.bytes - normal.bytes) / (double[shape] - normal[shape]);
  return String(Math.round(normal[shape] + (stopped.usedBytes - normal.bytes) / bytesPerLevel));
}

/** Makes CI print the log, which it does for failed tests only. */
function failOnPurpose(): never {
  throw new Error(
    "This version only measures the depth of scripts. Remove this check before the merge.",
  );
}

test.describe("script call stack", () => {
  test.describe.configure({ timeout: 300_000 });

  test.beforeEach(async ({ page }) => {
    // Any page of the server will do: workers need its origin and its isolation headers.
    const response = await page.goto(moduleUrl);
    expect(response?.ok(), "the package must serve the module").toBe(true);
  });

  test("twice the limit is safe", async ({ page }) => {
    // Without enough stack in linear memory, the engine would silently use a lower limit.
    const normal = await readDepths(page, 1);
    const double = await readDepths(page, 2);
    // It is a little more than twice as deep, because what is active before counts only once.
    expect(double.function / normal.function).toBeGreaterThan(1.9);
    expect(double.function / normal.function).toBeLessThan(2.15);

    const problems: string[] = [];
    for (let round = 1; round <= kRounds; ++round) {
      const state = round === kRounds ? "warm" : "fresh";
      for (const name of kScripts) {
        const found = problem(await runModule(page, 2, [...kStates[state], name]), 1);
        if (found) problems.push(`round ${round}, ${state}, ${name}: ${found}`);
      }
    }
    expect(problems).toEqual([]);
  });

  test("report larger limits", async ({ browserName, page }) => {
    for (const factor of kLargerFactors) {
      for (const name of kScripts) {
        const found = problem(await runModule(page, factor, [name]), 1)?.slice(0, 300);
        console.log(
          `script-stack-depth: browser=${browserName} script=${name} factor=${factor} ` +
            `result=${found ?? "safe"}`,
        );
      }
    }
    failOnPurpose();
  });

  test("measure the depth", async ({ browserName, page }) => {
    const normal = await readDepths(page, 1);
    const double = await readDepths(page, 2);
    const report = (state: string, shape: string, depth: string) =>
      console.log(
        `script-stack-depth: browser=${browserName} shape=${shape} state=${state} depth=${depth}`,
      );
    for (const shape of kShapes) {
      report("limit", shape, String(normal[shape]));
      for (const [state, before] of Object.entries(kStates)) {
        report(state, shape, await measureDepth(page, before, shape, normal, double));
      }
    }
    failOnPurpose();
  });
});
