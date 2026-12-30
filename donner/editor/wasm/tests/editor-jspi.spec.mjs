import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";
import vm from "node:vm";

const source = await readFile(new URL("../editor-jspi.js", import.meta.url), "utf8");
const probeUrl = "https://example.test/editor/v1/editor-jspi.js";
const kInitialDetail = "A local-first editor powered by WebAssembly";
const kSlowDetail = "Still waiting for the browser. This can take longer on a busy computer.";

/** Timers that run only when a test moves the time forward. */
class FakeClock {
  constructor() {
    this.now = 0;
    this.nextId = 1;
    this.timers = new Map();
  }

  setTimeout(callback, delayMs = 0) {
    const id = this.nextId++;
    this.timers.set(id, { at: this.now + delayMs, callback });
    return id;
  }

  advanceTo(time) {
    for (;;) {
      const due = [...this.timers].filter(([, timer]) => timer.at <= time)
        .sort(([, a], [, b]) => a.at - b.at)[0];
      if (!due) break;
      const [id, timer] = due;
      this.timers.delete(id);
      this.now = timer.at;
      timer.callback();
    }
    this.now = time;
  }
}

/** Creates a context whose suspension API returns the value of the promise at once. */
function makeContext(globals, { suspending = true, promising = true, memory = true } = {}) {
  const context = vm.createContext(globals);
  context.suspending = suspending;
  context.promising = promising;
  context.memory = memory;
  vm.runInContext(
    `WebAssembly.Suspending = suspending ? function () { return () => 7; } : undefined;
     WebAssembly.promising = promising ? (run) => async () => run() : undefined;
     if (!memory) WebAssembly.Memory = function () { throw new RangeError("no memory left"); };`,
    context,
  );
  return context;
}

/** Runs the script as the page does, with a worker that answers only when the test says so. */
function loadPage(options = {}) {
  const page = createPage(options);
  page.run();
  return page;
}

function createPage(
  { fallback = false, isolated = true, jspi = true, workerThrows = false, holdTimers = false } = {},
) {
  const clock = new FakeClock();
  const elements = {
    "loading-screen": { hidden: false },
    status: { textContent: "Checking renderer support…" },
    "loading-detail": { textContent: kInitialDetail },
    "capability-error": { hidden: true },
    "capability-error-detail": { textContent: "" },
  };
  const page = { clock, elements, root: { dataset: {} }, scripts: [], warnings: [], workers: [] };
  class FakeWorker {
    constructor(url) {
      if (workerThrows) throw new Error("blocked by policy");
      this.url = url;
      this.listeners = new Map();
      this.terminated = false;
      page.workers.push(this);
    }
    addEventListener(type, listener) {
      this.listeners.set(type, listener);
    }
    terminate() {
      this.terminated = true;
    }
    send(type, event) {
      if (!this.terminated) this.listeners.get(type)?.(event);
    }
  }
  const documentStub = {
    body: { appendChild: (script) => page.scripts.push(script) },
    createElement: () => ({ dataset: {}, addEventListener() {} }),
    currentScript: { hasAttribute: () => fallback, src: probeUrl },
    documentElement: page.root,
    getElementById: (id) => elements[id] ?? null,
  };
  const context = makeContext({
    URL,
    Worker: FakeWorker,
    clearTimeout: (id) => clock.timers.delete(id),
    console: { warn: (...args) => page.warnings.push(args.join(" ")) },
    crossOriginIsolated: isolated,
    document: documentStub,
    performance: { now: () => clock.now },
    // default-runtime-selection.spec.ts holds the timers that are set while this script runs.
    setTimeout: (callback, delayMs) =>
      holdTimers && documentStub.currentScript ? 0 : clock.setTimeout(callback, delayMs),
  }, { promising: jspi });
  page.run = () => {
    vm.runInContext(source, context, { filename: "editor-jspi.js" });
    documentStub.currentScript = null;
  };
  return page;
}

/** What the user sees and which runtime starts. */
function stateOf(page) {
  return {
    errorCard: page.elements["capability-error"].hidden
      ? null
      : page.elements["capability-error-detail"].textContent,
    loading: !page.elements["loading-screen"].hidden,
    probe: page.root.dataset.jspiProbe,
    runtimes: page.scripts.map((script) => script.dataset.runtime ?? "jspi"),
  };
}

/** Runs the script as a worker does and returns its answer. */
function workerAnswer({ isolated = true, ...api } = {}) {
  return new Promise((resolve) => {
    const context = makeContext({
      crossOriginIsolated: isolated,
      postMessage: resolve,
      setTimeout,
    }, api);
    vm.runInContext(source, context, { filename: "editor-jspi.js" });
  });
}

const kLoading = { errorCard: null, loading: true, runtimes: [] };
const kUnsupportedCard = "This package requires browser-managed WebAssembly suspension. "
  + "Use the standard editor package for this browser.";

for (const fallback of [false, true]) {
  const name = fallback ? "package with a fallback" : "JSPI-only package";

  test(`${name}: a worker that answers after 7 s starts the JSPI runtime`, () => {
    const page = loadPage({ fallback });
    page.clock.advanceTo(7000);
    assert.deepEqual(stateOf(page), { ...kLoading, probe: "waiting for the worker" });
    page.workers[0].send("message", { data: true });
    assert.deepEqual(stateOf(page), { ...kLoading, probe: "supported", runtimes: ["jspi"] });
    assert.equal(page.root.dataset.jspiProbeMs, "7000");
    assert.equal(page.workers[0].terminated, true);
    page.clock.advanceTo(120000);
    assert.deepEqual(stateOf(page).runtimes, ["jspi"]);
    assert.deepEqual(page.warnings, []);
  });

  test(`${name}: the page says after 5 s that it is still waiting, until the answer comes`, () => {
    const page = loadPage({ fallback });
    const detail = page.elements["loading-detail"];
    page.clock.advanceTo(4999);
    assert.equal(detail.textContent, kInitialDetail);
    page.clock.advanceTo(5000);
    assert.equal(detail.textContent, kSlowDetail);
    assert.deepEqual(stateOf(page), { ...kLoading, probe: "waiting for the worker" });
    page.clock.advanceTo(29999);
    assert.deepEqual(stateOf(page), { ...kLoading, probe: "waiting for the worker" });
    page.workers[0].send("message", { data: true });
    assert.equal(detail.textContent, kInitialDetail);
    assert.deepEqual(stateOf(page).runtimes, ["jspi"]);
  });

  test(`${name}: an answer within 5 s never shows the waiting text`, () => {
    const page = loadPage({ fallback });
    page.clock.advanceTo(1000);
    page.workers[0].send("message", { data: true });
    page.clock.advanceTo(120000);
    assert.equal(page.elements["loading-detail"].textContent, kInitialDetail);
  });

  test(`${name}: every timer of the wait can be held by a test of the runtime selection`, () => {
    const page = loadPage({ fallback, holdTimers: true });
    page.clock.advanceTo(120000);
    assert.deepEqual(stateOf(page), { ...kLoading, probe: "waiting for the worker" });
    assert.equal(page.elements["loading-detail"].textContent, kInitialDetail);
    page.workers[0].send("message", { data: true });
    assert.deepEqual(stateOf(page).runtimes, ["jspi"]);
  });
}

test("a page without the loading text fails before it starts a worker", () => {
  const page = createPage();
  delete page.elements["loading-detail"];
  assert.throws(() => page.run(), { name: "TypeError" });
  assert.equal(page.workers.length, 0);
});

test("JSPI-only package: a missing answer is reported as slow, and a late answer still counts", () => {
  const page = loadPage();
  page.clock.advanceTo(60000);
  assert.deepEqual(stateOf(page), { ...kLoading, probe: "no answer from the worker" });
  assert.equal(
    page.elements["loading-detail"].textContent,
    kSlowDetail + " If nothing changes, reload the page.",
  );
  assert.match(page.warnings.join("\n"), /no answer from the worker/);
  assert.equal(page.workers[0].terminated, false);

  page.workers[0].send("message", { data: true });
  assert.deepEqual(stateOf(page), { ...kLoading, probe: "supported", runtimes: ["jspi"] });
  assert.equal(page.elements["loading-detail"].textContent, kInitialDetail);
});

test("JSPI-only package: a late refusal is still a refusal", () => {
  const page = loadPage();
  page.clock.advanceTo(60000);
  page.workers[0].send("message", { data: "the worker has no suspension API" });
  assert.deepEqual(stateOf(page), {
    errorCard: kUnsupportedCard,
    loading: false,
    probe: "unsupported: the worker has no suspension API",
    runtimes: [],
  });
});

test("package with a fallback: a missing answer selects Asyncify once, and says why", () => {
  const page = loadPage({ fallback: true });
  page.clock.advanceTo(29999);
  assert.deepEqual(stateOf(page).runtimes, []);
  page.clock.advanceTo(30000);
  assert.equal(page.elements["loading-detail"].textContent, kInitialDetail);
  page.clock.advanceTo(60000);
  assert.deepEqual(stateOf(page), {
    ...kLoading,
    probe: "no answer from the worker",
    runtimes: ["asyncify"],
  });
  assert.match(page.warnings.join("\n"), /no answer from the worker/);
  assert.equal(page.workers[0].terminated, true);
});

test("a refusal by the worker is final at once", () => {
  const refusal = { data: "the worker has no suspension API" };
  const only = loadPage();
  only.workers[0].send("message", refusal);
  assert.deepEqual(stateOf(only), {
    errorCard: kUnsupportedCard,
    loading: false,
    probe: "unsupported: the worker has no suspension API",
    runtimes: [],
  });
  const both = loadPage({ fallback: true });
  both.workers[0].send("message", refusal);
  assert.deepEqual(stateOf(both).runtimes, ["asyncify"]);
  // A browser without the API is ordinary, not a problem to report.
  assert.deepEqual([...only.warnings, ...both.warnings], []);
});

test("a page without the API or without isolation is refused without a worker", () => {
  const without = {
    "the page has no suspension API": { jspi: false },
    "the page is not cross-origin isolated": { isolated: false },
  };
  for (const [reason, options] of Object.entries(without)) {
    const page = loadPage(options);
    assert.deepEqual(stateOf(page), {
      errorCard: kUnsupportedCard,
      loading: false,
      probe: `unsupported: ${reason}`,
      runtimes: [],
    });
    assert.equal(page.workers.length, 0);
    assert.deepEqual(stateOf(loadPage({ ...options, fallback: true })).runtimes, ["asyncify"]);
  }
});

test("a worker that cannot run says nothing about the browser", () => {
  const failed = loadPage();
  failed.workers[0].send("error", { message: "script did not load" });
  const blocked = loadPage({ workerThrows: true });
  assert.equal(stateOf(failed).probe, "worker error: script did not load");
  assert.equal(stateOf(blocked).probe, "worker error: blocked by policy");
  for (const page of [failed, blocked]) {
    assert.match(stateOf(page).errorCard, /could not run.*reload the page/i);
    assert.doesNotMatch(stateOf(page).errorCard, /for this browser/);
    assert.match(page.warnings.join("\n"), /worker error/);
  }
  const both = loadPage({ fallback: true });
  both.workers[0].send("error", {});
  assert.deepEqual(stateOf(both).runtimes, ["asyncify"]);
});

test("the worker answers true, or the reason why not", async () => {
  assert.equal(await workerAnswer(), true);
  assert.equal(await workerAnswer({ promising: false }), "the worker has no suspension API");
  assert.equal(await workerAnswer({ suspending: false }), "the worker has no suspension API");
  assert.equal(await workerAnswer({ isolated: false }), "the worker is not cross-origin isolated");
  assert.equal(
    await workerAnswer({ memory: false }),
    "the check failed: RangeError: no memory left",
  );
});
