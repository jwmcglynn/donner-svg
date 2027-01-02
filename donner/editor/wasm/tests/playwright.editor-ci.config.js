const { writeFileSync } = require("node:fs");
const base = require("./playwright.bazel.config.js");
const { firefoxLaunchOptions } = require("./firefox-launch-env.cjs");
const { browserExecutablePaths } = require("./prepare-browser-archives.js");

const name = process.env.DONNER_EDITOR_BROWSER_PROJECT;
function sourceConfig() {
  if (name === "composited-chromium") return require("./playwright.composited-chromium.bazel.config.js");
  if (name === "firefox-composited-invariants") return require("./playwright.composited-firefox.bazel.config.js");
  if (name === "chromium-default") return base;
  return require("./playwright.compatibility.config.js");
}

// The projects a lane runs, if they are more than the one it is named after.
const kLaneProjects = { "firefox-geode-resize": ["firefox-animation", "firefox-geode-resize"] };

const config = sourceConfig();
function selectedProject(projectName) {
  const selected = config.projects.find((project) => project.name === projectName);
  if (!selected) throw new Error("Unknown editor browser project: " + projectName);
  if (selected.use.browserName !== "firefox" || selected.use.launchOptions?.env) return selected;
  return {
    ...selected,
    use: {
      ...selected.use,
      launchOptions: {
        ...selected.use.launchOptions,
        ...firefoxLaunchOptions(process.env),
        firefoxUserPrefs: { "dom.webgpu.enabled": true },
      },
    },
  };
}

// Bazel starts a divided target once for each part, and fails it if the status file is missing.
const parts = Number(process.env.TEST_TOTAL_SHARDS || 1);
if (parts > 1) writeFileSync(process.env.TEST_SHARD_STATUS_FILE, "");

const projects = config.projects
  ? (kLaneProjects[name] ?? [name]).map(selectedProject)
  : [{ name: "", use: config.use }];
const engine = projects[0].use.browserName || "chromium";

module.exports = {
  ...base,
  ...config,
  globalTimeout: config.globalTimeout ?? 720000,
  // Without fullyParallel, a part gets whole files instead of single cases. The one worker still
  // runs its cases one after another, in the order of the file.
  fullyParallel: parts > 1,
  shard: parts > 1 ? { total: parts, current: Number(process.env.TEST_SHARD_INDEX) + 1 } : null,
  testMatch: "**/*.spec.ts",
  testIgnore: [],
  metadata: { pinnedBrowsers: [engine] },
  globalSetup: require.resolve("./editor-browser-setup.cjs"),
  use: {},
  projects: projects.map((project) => ({
    ...project,
    use: {
      ...project.use,
      headless: false,
      launchOptions: {
        ...project.use.launchOptions,
        executablePath: browserExecutablePaths(process.env)[engine],
      },
    },
  })),
  reporter: [
    ["list"],
    [require.resolve("./editor-browser-coverage.cjs")],
    // With remote execution, a missing test.xml costs a second action on a GPU worker.
    ...(process.env.XML_OUTPUT_FILE
      ? [["junit", { outputFile: process.env.XML_OUTPUT_FILE }]]
      : []),
  ],
};
