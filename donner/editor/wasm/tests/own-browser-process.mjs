import timing from "./test-timing.cjs";

const describeExit = ({ exitCode, signal }) => `exitCode=${exitCode}, signal=${signal}`;

/** Wait for `promise`, but no longer than `ms`. */
async function settledWithin(promise, ms) {
  let timer;
  const limit = new Promise((resolve) => {
    timer = setTimeout(resolve, ms);
  });
  await Promise.race([promise, limit]);
  clearTimeout(timer);
}

/**
 * Run one case in a browser process that no other case uses, and fail if that process ends early.
 *
 * A browser can end shortly after it closed a page, and then only the next page to open notices.
 * This opens and closes one blank page after the case, so that the case itself notices.
 *
 * @param {import("@playwright/test").BrowserType} browserType The browser to launch.
 * @param {object} launchOptions Options for `launchServer`.
 * @param {(browser: import("@playwright/test").Browser) => Promise<void>} run The case. It closes the contexts it opens.
 * @param {object} [options]
 * @param {number} [options.exitWaitMs] How long to wait for the exit code after the connection fails.
 */
export async function runInOwnBrowser(
  browserType,
  launchOptions,
  run,
  { exitWaitMs = timing.kStallGuardMs } = {},
) {
  const server = await browserType.launchServer(launchOptions);
  let exit;
  const exited = new Promise((resolve) => {
    server.on("close", (exitCode, signal) => {
      exit = { exitCode, signal };
      resolve();
    });
  });
  try {
    let failure;
    try {
      const browser = await browserType.connect(server.wsEndpoint());
      await run(browser);
      const blankPage = await browser.newPage();
      await blankPage.close();
    } catch (error) {
      failure = error;
      // The connection reports the loss before the process reports its exit code.
      await settledWithin(exited, exitWaitMs);
    }
    if (exit) {
      throw new Error(`The browser process ended during this case: ${describeExit(exit)}`, {
        cause: failure,
      });
    }
    if (failure) throw failure;
  } finally {
    if (!exit) await server.close();
  }
}
