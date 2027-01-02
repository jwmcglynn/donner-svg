import { expect, type Page, test } from "@playwright/test";

const baseUrl = process.env.DONNER_WASM_BASE_URL || "http://127.0.0.1:8000";

// Longer than the 30 s after which the page itself reports a missing answer, so a failed wait shows
// the outcome of the check.
const kStartTimeoutMs = 60_000;
test.describe.configure({ timeout: kStartTimeoutMs + 30_000 });

test.beforeEach(async ({ request }) => {
  const response = await request.get(`${baseUrl}/index.html`);
  expect(response.ok(), "the package must serve its index").toBe(true);
  expect(await response.text(), "the test must use the opt-in package").toContain(
    "<script src=\"editor-jspi.js\"></script>",
  );
});

type ProbeTestWindow = Window & { __donnerProbeWorkerConfigured?: boolean };

async function configureProbeWorker(page: Page, setup: string): Promise<() => Promise<boolean>> {
  await page.addInitScript((workerSetup) => {
    const BrowserWorker = Worker;
    window.Worker = class extends BrowserWorker {
      constructor(url: string | URL, options?: WorkerOptions) {
        const probe = new URL(url, location.href);
        if (!probe.pathname.endsWith("/editor-jspi.js")) {
          super(url, options);
          return;
        }
        // Use a real worker and its unchanged packaged probe after applying the test override.
        const source = workerSetup + "\nimportScripts(" + JSON.stringify(probe.href) + ");";
        const blob = URL.createObjectURL(new Blob([source], { type: "text/javascript" }));
        super(blob, options);
        const revoke = () => URL.revokeObjectURL(blob);
        this.addEventListener("message", revoke, { once: true });
        this.addEventListener("error", revoke, { once: true });
        (window as ProbeTestWindow).__donnerProbeWorkerConfigured = true;
      }
    };
  }, setup);
  return () =>
    page.evaluate(() => (window as ProbeTestWindow).__donnerProbeWorkerConfigured === true);
}

/** The outcome of the check as the page records it. A failure of a case then names the reason. */
function probeOutcome(page: Page): Promise<string | undefined> {
  return page.evaluate(() => document.documentElement.dataset.jspiProbe);
}

/** Expects that the page accepts the browser and that the editor presents its first frame. */
async function expectEditorStarts(page: Page): Promise<void> {
  await page.goto(`${baseUrl}/index.html`, { waitUntil: "domcontentloaded" });
  await expect.poll(
    () =>
      page.evaluate(() => ({
        firstFrame:
          (window as Window & { __donnerFirstFramePresented?: boolean }).__donnerFirstFramePresented
            === true,
        probe: document.documentElement.dataset.jspiProbe,
      })),
    { timeout: kStartTimeoutMs, message: "the check accepts the browser and the editor starts" },
  ).toEqual({ firstFrame: true, probe: "supported" });
}

async function expectUnsupportedBeforeModuleRequest(page: Page, reason: string): Promise<void> {
  const editorRequests: string[] = [];
  page.on("request", (request) => {
    if (/\/editor\.(?:js|wasm)$/.test(new URL(request.url()).pathname)) {
      editorRequests.push(request.url());
    }
  });

  await page.goto(`${baseUrl}/index.html`, { waitUntil: "domcontentloaded" });
  await expect.poll(() => probeOutcome(page), { timeout: kStartTimeoutMs })
    .toBe(`unsupported: ${reason}`);
  await expect(page.locator("#capability-error")).toBeVisible();
  await expect(page.locator("#capability-error-detail")).toContainText("standard editor package");
  // Only the bootstrap requests the module, and the page adds it in the same task that reports the
  // outcome. Without it no request can come later.
  await expect(page.locator("script[src*=\"editor-bootstrap.js\"]")).toHaveCount(0);
  expect(editorRequests).toHaveLength(0);
}

test("JSPI package refuses a page without suspension before requesting module bytes", async ({ page }) => {
  await page.addInitScript(() => {
    Object.defineProperty(WebAssembly, "Suspending", { value: undefined, configurable: true });
  });
  await expectUnsupportedBeforeModuleRequest(page, "the page has no suspension API");
});

test("JSPI package refuses a worker without suspension before requesting module bytes", async ({ page }) => {
  const workerConfigured = await configureProbeWorker(
    page,
    "Object.defineProperty(WebAssembly, \"promising\", { value: undefined });",
  );
  await expectUnsupportedBeforeModuleRequest(page, "the worker has no suspension API");
  expect(await workerConfigured(), "the page passed the first check and reached the worker").toBe(
    true,
  );
});

test("JSPI preflight does not depend on an animation frame in its probe worker", async ({ page }) => {
  const workerConfigured = await configureProbeWorker(
    page,
    "globalThis.requestAnimationFrame = () => 0;",
  );
  await expectEditorStarts(page);
  expect(await workerConfigured(), "the probe worker received the paused rAF override").toBe(true);
});

test("JSPI package starts if its probe worker answers late", async ({ page }) => {
  // The worker sleeps before it runs the probe, as if a busy machine started it late.
  const workerConfigured = await configureProbeWorker(
    page,
    "Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 7000);",
  );
  await expectEditorStarts(page);
  expect(await workerConfigured(), "the probe worker received the delay").toBe(true);
  const waitedMs = await page.evaluate(() => Number(document.documentElement.dataset.jspiProbeMs));
  expect(waitedMs, "the page waited for the late answer").toBeGreaterThan(6000);
});
