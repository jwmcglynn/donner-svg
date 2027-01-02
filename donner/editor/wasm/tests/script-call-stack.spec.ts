import { expect, type Page, test } from "@playwright/test";

// Runs the module of //donner/script/tests/wasm:script_call_stack_test in browsers. A browser has
// its own stack for calls, which the script engine can only estimate, and it stops the module if a
// script overflows it. So scripts must also be safe with twice the normal limit.
//
// Preview runs in a worker, and so does the module here. Browsers compile functions that run often,
// and never go back, so each state is measured in a worker of its own. The module is linked with
// Asyncify, as the editor for browsers without JSPI is.
//
// The first test runs scripts with twice the limit, which the engine has to end. The second one goes
// until the browser itself stops the module, and compares that depth with the one that the limit
// allows. This ends the worker, and no other run sees it.
const baseUrl = process.env.DONNER_WASM_BASE_URL || "http://127.0.0.1:8000";
const moduleUrl = `${baseUrl}/script_call_stack_module.js`;

// Names from ScriptCallStack.cc: the scripts of the smoke test, eight that call themselves through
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
  "pathValue",
  "supports",
  "deepBox",
  "deepHit",
];
const kRounds = 5;

// Shapes from ScriptCallStack.cc, and how often each worker runs one before it measures it.
const kShapes = [
  "function",
  "json",
  "parentheses",
  "functions",
  "attribute",
  "setter",
  "pathData",
  "events",
  "blur",
];
const kStates = { fresh: 0, warm: 50, hot: 5000 };
// The depth is measured with this many times the normal limit.
const kMeasuredFactor = 16;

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
 * Goes too deep in one way, and returns how deep the browser let it go: a number, infinity if a
 * stack error of the engine came first, or not a number if neither of them ended the script. The
 * engine counts the same bytes for each level, so two depths that it allows give the rest.
 */
async function measureDepth(
  page: Page,
  runsBefore: number,
  shape: string,
  normal: Depths,
  double: Depths,
): Promise<number> {
  const before = runsBefore ? [`warm:${runsBefore}:${shape}`] : [];
  const { lines, stopped } = await runModule(page, kMeasuredFactor, [...before, `deep:${shape}`]);
  if (!stopped) return lines.some((line) => /^DEEP errors=.*stack/i.test(line)) ? Infinity : NaN;
  if (!stopped.usedBytes) return NaN;
  const bytesPerLevel = (double.bytes - normal.bytes) / (double[shape] - normal[shape]);
  return Math.floor(normal[shape] + (stopped.usedBytes - normal.bytes) / bytesPerLevel);
}

test.describe("script call stack", () => {
  test.describe.configure({ timeout: 400_000 });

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
        const before = kStates[state] ? [`warm:${kStates[state]}`] : [];
        const found = problem(await runModule(page, 2, [...before, name]), 1);
        if (found) problems.push(`round ${round}, ${state}, ${name}: ${found}`);
      }
    }
    expect(problems).toEqual([]);
  });

  test("the browser has stack for twice the depth", async ({ browserName, page }) => {
    const normal = await readDepths(page, 1);
    const double = await readDepths(page, 2);
    const depths: string[] = [];
    const problems: string[] = [];
    for (const shape of kShapes) {
      for (const [state, runsBefore] of Object.entries(kStates)) {
        const depth = await measureDepth(page, runsBefore, shape, normal, double);
        const text = `${shape}, ${state}: ${
          depth === Infinity ? "the limit of the engine came first" : depth
        }, the limit allows ${normal[shape]}`;
        console.log(`script-stack-depth: ${browserName}, ${text}`);
        depths.push(text);
        // An unknown depth is a problem too.
        if (!(depth >= 2 * normal[shape])) problems.push(text);
      }
    }
    expect(problems, `all depths in ${browserName}:\n${depths.join("\n")}\n`).toEqual([]);
  });
});
