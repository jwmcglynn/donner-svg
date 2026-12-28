import { test as base } from "@playwright/test";
import { runInOwnBrowser } from "./own-browser-process.mjs";

// Playwright allows a browser launch 180 s. The rest is room to open or close a page. This is a
// stall guard: the launch is not part of the case's own time.
const kOwnBrowserTimeoutMs = 240_000;

/**
 * A `test` whose every case starts its own browser process. If that process ends, the case that ran
 * in it fails with the exit code or signal, and no other case is affected.
 */
export const ownBrowserTest = base.extend({
  context: [async ({ playwright, browserName, headless, launchOptions }, use) => {
    const options = { ...launchOptions, headless, handleSIGINT: false };
    await runInOwnBrowser(playwright[browserName], options, async (browser) => {
      const context = await browser.newContext();
      await use(context);
      await context.close();
    });
  }, { scope: "test", timeout: kOwnBrowserTimeoutMs }],
});
