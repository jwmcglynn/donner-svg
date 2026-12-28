import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import test from "node:test";
import { runInOwnBrowser } from "./own-browser-process.mjs";

/** A browser whose process ends where a test says so. Every call is recorded in `calls`. */
function fakeBrowser({ onBlankPage = () => {} } = {}) {
  const calls = [];
  const server = new EventEmitter();
  server.wsEndpoint = () => "ws://browser";
  server.close = async () => {
    calls.push("server.close");
    server.emit("close", 0, null);
  };
  const browser = {
    newPage: async () => {
      calls.push("newPage");
      await onBlankPage(server);
      return { close: async () => calls.push("page.close") };
    },
  };
  const type = {
    launchServer: async (options) => {
      calls.push(["launchServer", options]);
      return server;
    },
    connect: async (endpoint) => {
      calls.push(["connect", endpoint]);
      return browser;
    },
  };
  return { browser, calls, server, type };
}

test("a case runs in its own browser and opens a blank page before the browser closes", async () => {
  const { browser, calls, type } = fakeBrowser();
  await runInOwnBrowser(type, { headless: false }, async (given) => {
    assert.equal(given, browser);
    calls.push("case");
  });
  assert.deepEqual(calls, [
    ["launchServer", { headless: false }],
    ["connect", "ws://browser"],
    "case",
    "newPage",
    "page.close",
    "server.close",
  ]);
});

test("a browser that ends after the case fails that case with its signal", async () => {
  const lost = new Error("browser.newPage: Target page, context or browser has been closed");
  const { calls, type } = fakeBrowser({
    onBlankPage: (server) => {
      // The exit code arrives after the lost connection, as it does for a real process.
      setImmediate(() => server.emit("close", null, "SIGSEGV"));
      throw lost;
    },
  });
  await assert.rejects(runInOwnBrowser(type, {}, async () => {}), (error) => {
    assert.equal(
      error.message,
      "The browser process ended during this case: exitCode=null, signal=SIGSEGV",
    );
    assert.equal(error.cause, lost);
    return true;
  });
  assert.ok(!calls.includes("server.close"), "a process that ended is not closed again");
});

test("a browser that ends without failing a call still fails the case", async () => {
  const { type } = fakeBrowser({ onBlankPage: (server) => server.emit("close", 1, null) });
  await assert.rejects(runInOwnBrowser(type, {}, async () => {}), {
    message: "The browser process ended during this case: exitCode=1, signal=null",
  });
});

test("a failure in a browser that keeps running is reported unchanged, and the browser is closed", async () => {
  const failure = new Error("browser.newContext: invalid option");
  const { calls, type } = fakeBrowser();
  await assert.rejects(
    runInOwnBrowser(type, {}, async () => {
      throw failure;
    }, { exitWaitMs: 1 }),
    (error) => error === failure,
  );
  assert.equal(calls.at(-1), "server.close");
});
