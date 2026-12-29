// The optional package probes a worker export that actually suspends across a Promise.
(function () {
  "use strict";

  // How long the page waits for the probe worker before it acts on a missing answer. The probe is
  // short, but a busy machine can start the worker many seconds late. A wrong guess costs a user of
  // the default package a larger download and slower code for the whole session, so wait much longer
  // than a start should take.
  const kNoAnswerMs = 30000;

  // When the page tells the user that the wait is longer than usual.
  const kSlowAnswerMs = 5000;
  const kSlowAnswerText = "Still waiting for the browser. This can take longer on a busy computer.";

  function hasJspi() {
    return typeof WebAssembly !== "undefined"
      && typeof WebAssembly.Suspending === "function"
      && typeof WebAssembly.promising === "function";
  }

  // Resolves to true, or to the reason why this worker cannot run the JSPI build.
  async function probeWorker() {
    if (!hasJspi()) return "the worker has no suspension API";
    if (!globalThis.crossOriginIsolated) return "the worker is not cross-origin isolated";

    // (module
    //   (import "host" "wait" (func $wait (result i32)))
    //   (func (export "run") (result i32) call $wait))
    const module = new Uint8Array([
      0, 97, 115, 109, 1, 0, 0, 0,
      1, 5, 1, 96, 0, 1, 127,
      2, 13, 1, 4, 104, 111, 115, 116, 4, 119, 97, 105, 116, 0, 0,
      3, 2, 1, 0,
      7, 7, 1, 3, 114, 117, 110, 0, 1,
      10, 6, 1, 4, 0, 16, 0, 11,
    ]);
    // Match the editor's shared-memory worker requirements as well as its asynchronous call.
    const memory = new WebAssembly.Memory({ initial: 1, maximum: 1, shared: true });
    if (!(memory.buffer instanceof SharedArrayBuffer)) return "the worker has no shared memory";
    const wait = new WebAssembly.Suspending(() => new Promise((resolve) => {
      setTimeout(() => resolve(7), 0);
    }));
    const { instance } = await WebAssembly.instantiate(module, { host: { wait } });
    const run = WebAssembly.promising(instance.exports.run);
    // A worker animation frame may be paused in a hidden document. The timer still exercises
    // a fresh JavaScript stack without making visibility part of the capability decision.
    return await new Promise((resolve, reject) => {
      setTimeout(() => {
        try {
          run().then((value) => {
            resolve(value === 7 || "the suspended call returned a wrong value");
          }, reject);
        } catch (error) {
          reject(error);
        }
      }, 0);
    });
  }

  if (typeof document === "undefined") {
    probeWorker().then(
      (answer) => globalThis.postMessage(answer),
      (error) => globalThis.postMessage("the check failed: " + error),
    );
    return;
  }

  function showFailure(message) {
    document.getElementById("loading-screen").hidden = true;
    document.getElementById("capability-error-detail").textContent = message;
    document.getElementById("capability-error").hidden = false;
  }

  const selector = document.currentScript;
  const probeUrl = selector.src;
  const canFallback = selector.hasAttribute("data-asyncify-fallback");

  // Keeps the outcome on the page, so that a report or a test can tell the cases apart.
  function record(outcome) {
    document.documentElement.dataset.jspiProbe = outcome;
  }

  function start(runtime) {
    const bootstrap = document.createElement("script");
    bootstrap.src = new URL("editor-bootstrap.js", probeUrl).href;
    if (runtime) bootstrap.dataset.runtime = runtime;
    bootstrap.addEventListener("error", () => {
      showFailure("Unable to load the editor bootstrap.");
    }, { once: true });
    document.body.appendChild(bootstrap);
  }

  // The browser cannot run the JSPI build.
  function refuse(reason) {
    record("unsupported: " + reason);
    if (canFallback) {
      start("asyncify");
      return;
    }
    showFailure(
      "This package requires browser-managed WebAssembly suspension. "
        + "Use the standard editor package for this browser.",
    );
  }

  // The probe did not run, which says nothing about the browser.
  function reportWorkerError(reason) {
    record("worker error: " + reason);
    console.warn("[donner] JSPI check: worker error: " + reason);
    if (canFallback) {
      start("asyncify");
      return;
    }
    showFailure(
      "The check for browser-managed WebAssembly suspension could not run. "
        + "Reload the page to try again.",
    );
  }

  if (!hasJspi()) {
    refuse("the page has no suspension API");
    return;
  }
  if (!globalThis.crossOriginIsolated) {
    refuse("the page is not cross-origin isolated");
    return;
  }
  if (typeof Worker !== "function") {
    refuse("the page has no workers");
    return;
  }

  const loadingDetail = document.getElementById("loading-detail");
  const initialDetail = loadingDetail.textContent;
  const startedMs = performance.now();
  record("waiting for the worker");
  let worker;
  try {
    worker = new Worker(probeUrl);
  } catch (error) {
    reportWorkerError(error.message);
    return;
  }

  const slowAnswer = setTimeout(() => {
    loadingDetail.textContent = kSlowAnswerText;
  }, kSlowAnswerMs);
  const deadline = setTimeout(() => {
    record("no answer from the worker");
    console.warn("[donner] JSPI check: no answer from the worker after " + kNoAnswerMs + " ms");
    if (canFallback) {
      settle();
      start("asyncify");
      return;
    }
    // This package has no other runtime, so a late answer is still worth more than an error.
    loadingDetail.textContent = kSlowAnswerText + " If nothing changes, reload the page.";
  }, kNoAnswerMs);

  let settled = false;
  // Ends the wait. Returns false if it had already ended.
  function settle() {
    if (settled) return false;
    settled = true;
    clearTimeout(slowAnswer);
    clearTimeout(deadline);
    worker.terminate();
    const waitedMs = Math.round(performance.now() - startedMs);
    document.documentElement.dataset.jspiProbeMs = String(waitedMs);
    loadingDetail.textContent = initialDetail;
    return true;
  }
  worker.addEventListener("message", (event) => {
    if (!settle()) return;
    if (event.data === true) {
      record("supported");
      start();
    } else {
      refuse(event.data);
    }
  }, { once: true });
  worker.addEventListener("error", (event) => {
    if (settle()) reportWorkerError(event.message || "the script did not load");
  }, { once: true });
})();
