const { defineConfig, devices } = require("@playwright/test");
const { kBrowserLaunchTimeoutMs, stallGuardFor } = require("./test-timing.cjs");

module.exports = defineConfig({
  testDir: ".",
  testMatch: [
    "smoke.spec.ts",
    "browser-presentation-regression.spec.ts",
    "browser-surface-recovery.spec.ts",
    "browser-backend-selection.spec.ts",
    "default-runtime-selection.spec.ts",
  ],
  timeout: 30000,
  // Web-first assertions wait for a state; bound them by the shared stall guard, not a latency.
  expect: { timeout: stallGuardFor(30000) },
  workers: 1,
  projects: [
    {
      // The first case measures a cold start, so these cases have a project, and with it a browser
      // process, of their own, and no other Firefox project comes before it.
      name: "firefox-animation",
      timeout: 90000,
      grep: [
        /animation preview plays/,
        /page screenshots keep the canvas/,
        /leaving the page asks/,
      ],
      use: {
        ...devices["Desktop Firefox"],
        browserName: "firefox",
        ignoreHTTPSErrors: true,
        launchOptions: { timeout: kBrowserLaunchTimeoutMs },
      },
    },
    {
      name: "firefox-geode-resize",
      // Gecko's first worker-presented WebGPU frame can arrive well after the worker finishes.
      // Keep the visual pixel assertions intact while budgeting boot and first presentation.
      timeout: 90000,
      grep: [
        /default editor runtime selection/,
        /ordinary document presentation stays on the GPU/,
        /Geode Wasm View overlays render tile metadata and sparse Slug triangle edges/,
        /Firefox keeps Basic Shapes resize pixels and outline synchronized/,
        /Firefox keeps the dragged shape and its selection outline in every drag frame/,
        /Firefox never exposes the checkerboard while dragging a Splash letter/,
        /the surface frame probe reports canvas work submitted after its task ended/,
        /Firefox capture sentinel survives an opaque canvas clear/,
        /Firefox host counters record a refused surface frame and later recovery/,
        /Firefox restores the Splash canvas after transient surface loss/,
        /Firefox renders every visible Splash layer thumbnail/,
        /Firefox hands a blocked thumbnail renderer to a foreground sample load/,
        /Preview ends scripts that call without end/,
        /script call stack/,
      ],
      use: {
        ...devices["Desktop Firefox"],
        browserName: "firefox",
        ignoreHTTPSErrors: true,
        screenshot: "only-on-failure",
        viewport: { width: 1200, height: 750 },
      },
    },
    {
      name: "webkit-geode-carousel",
      timeout: 90000,
      grep: [
        /default editor runtime selection/,
        /carousel loads Basic Shapes on the first interactive frame/,
        /Preview ends scripts that call without end/,
        /script call stack/,
        /WebKit Geode survives a burst of drag wakeups without fatal errors/,
      ],
      use: {
        ...devices["Desktop Safari"],
        browserName: "webkit",
        ignoreHTTPSErrors: true,
      },
    },
  ],
});
