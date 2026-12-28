import { expect, test as sharedBrowserTest } from "@playwright/test";
import { ownBrowserTest } from "./own-browser";
import { stallGuardFor } from "./test-timing";

// Firefox has crashed at the end of these cases, and the next case then failed in its place.
const test = process.env.DONNER_EDITOR_BROWSER_PROJECT?.startsWith("firefox-")
  ? ownBrowserTest
  : sharedBrowserTest;
const baseUrl = process.env.DONNER_WASM_BASE_URL || "http://127.0.0.1:8000";
const runtimePath = /\/(editor(?:-asyncify)?\.(?:js|wasm))$/;

test.describe("default editor runtime selection", () => {
  for (const fallback of [false, true]) {
    const behavior = fallback ? "resumes with Asyncify when its probe worker lacks JSPI"
      : "renders with the browser's native JSPI";
    test(behavior, async ({ page, context }, info) => {
      if (fallback) {
        // Only the capability probe changes. The editor's own workers use the real browser.
        await page.addInitScript(() => {
          const BrowserWorker = window.Worker;
          window.Worker = class extends BrowserWorker {
            constructor(url: string | URL, options?: WorkerOptions) {
              const src = new URL(url, location.href);
              if (!src.pathname.endsWith("/editor-jspi.js")) {
                super(url, options);
                return;
              }
              const body = 'Object.defineProperty(WebAssembly, "promising", {value: undefined});\n'
                + "importScripts(" + JSON.stringify(src.href) + ");";
              const blob = URL.createObjectURL(new Blob([body], { type: "text/javascript" }));
              super(blob, options);
              this.addEventListener("message", () => URL.revokeObjectURL(blob), { once: true });
              this.addEventListener("error", () => URL.revokeObjectURL(blob), { once: true });
              document.documentElement.dataset.probeWorkerWithoutJspi = "true";
            }
          };
        });
      }

      if (!fallback) {
        // The page uses Asyncify if its probe worker does not answer within 5 s, the deadline in
        // editor-jspi.js. A browser that has just started on a busy machine may need longer. This
        // case checks which runtime a browser with JSPI gets, not how fast its first worker starts.
        await page.addInitScript((stallGuardMs) => {
          const kProbeDeadlineMs = 5000;
          const browserSetTimeout = window.setTimeout.bind(window);
          const patched = (handler: TimerHandler, ms?: number, ...args: unknown[]) =>
            browserSetTimeout(handler, ms === kProbeDeadlineMs ? stallGuardMs : ms, ...args);
          window.setTimeout = patched as typeof window.setTimeout;
          const BrowserWorker = window.Worker;
          window.Worker = class extends BrowserWorker {
            constructor(url: string | URL, options?: WorkerOptions) {
              super(url, options);
              if (!new URL(url, location.href).pathname.endsWith("/editor-jspi.js")) return;
              const started = performance.now();
              document.documentElement.dataset.probeResult = "started, no answer";
              const record = (answer: string) => {
                const ms = Math.round(performance.now() - started);
                document.documentElement.dataset.probeResult = answer + " after " + ms + " ms";
              };
              this.addEventListener("message", (event) => record(String(event.data)), { once: true });
              this.addEventListener("error", (event) => record("error " + event.message), { once: true });
            }
          };
        }, stallGuardFor(info.timeout));
      }

      const requested = new Set<string>();
      context.on("request", (request) => {
        const name = runtimePath.exec(new URL(request.url()).pathname)?.[1];
        if (name) requested.add(name);
      });
      const url = new URL("index.html", baseUrl.replace(/\/?$/, "/"));
      url.searchParams.set("wgpuReadbackStats", "1");
      await page.goto(url.href, { waitUntil: "domcontentloaded" });
      await expect(page.locator("script[data-asyncify-fallback]")).toHaveCount(1);
      const pixels = () => page.evaluate(() => {
        const app = window as Window & {
          __donnerFirstFramePresented?: boolean;
          __donnerWgpuReadbackStats?: { renderPane?: { coloredPixels: number } };
        };
        return app.__donnerFirstFramePresented ? app.__donnerWgpuReadbackStats?.renderPane?.coloredPixels ?? 0 : 0;
      });
      await expect.poll(pixels, { timeout: 60000, message: "the selected runtime presents artwork" })
        .toBeGreaterThan(0);
      if (fallback) await expect(page.locator("html")).toHaveAttribute("data-probe-worker-without-jspi", "true");
      const runtime = fallback ? "editor-asyncify" : "editor";
      const expected = [runtime + ".js", runtime + ".wasm"];
      const transfers = await page.evaluate(() => performance.getEntriesByType("resource")
        .map((entry) => entry as PerformanceResourceTiming)
        .filter((entry) => /\/editor(?:-asyncify)?\.(?:js|wasm)$/.test(new URL(entry.name).pathname))
        .map((entry) => ({ file: new URL(entry.name).pathname.split("/").pop()!,
          encodedBytes: entry.encodedBodySize, transferBytes: entry.transferSize })));
      const probe = fallback ? "replaced by this test"
        : await page.evaluate(() => document.documentElement.dataset.probeResult ?? "not started");
      // Also shown when the case passes, so that a slow answer is visible before it matters.
      console.log("JSPI probe worker: " + probe);
      await info.attach("selected-runtime", { contentType: "application/json",
        body: JSON.stringify({ selected: runtime, probe, requests: [...requested], transfers, coloredPixels: await pixels() }) });
      expect([...requested].sort(), "JSPI probe worker: " + probe).toEqual(expected);
      expect([...new Set(transfers.map((t) => t.file))].sort()).toEqual(expected);
    });
  }
});
