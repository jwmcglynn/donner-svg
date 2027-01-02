import assert from "node:assert/strict";
import { existsSync, mkdtempSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import path from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import vm from "node:vm";
import { PNG } from "pngjs";

import {
  assertCallerProtocolFilesUnchanged,
  kCompletedReport,
  writeCallerProtocolFiles,
  writeIncompleteComparators,
} from "./incomplete-comparators.mjs";

// The page-free cases of browser-presentation-regression.spec.ts: they drive its capture, evidence
// and diagnosis helpers with fake pages, synthetic PNGs and fixed records, so they need no browser
// and run with the other Node tests instead of in a browser lane.
const require = createRequire(import.meta.url);
assert.ok(process.env.DONNER_PRESENTATION_EVIDENCE, "Bazel must provide the bundled helpers");
assert.ok(process.env.DONNER_BROWSER_GOLDEN_COMPARE, "Bazel must provide the native comparator");
const {
  basicShapesGateState,
  hasSuccessfulDiagnosticRequest,
  wgpuDiagnosticOutcome,
  canvasCaptureImplicatesApplication,
  captureEditorPage,
  armFailureCanvasEvidence,
  captureFailureCanvasEvidence,
  captureWithCanvasAccount,
  collectSplashStepFrameFailureReport,
  compareOverlayBitmap,
  comparePngBuffers,
  completedFrameMatchesCamera,
  cropLocalCssPng,
  boundFailureDiagnostic,
  diagnoseCanvasAfterState,
  diagnosePostFailureGpuReadback,
  formatSplashStepFrameFailureSummary,
  hasPresentedBasicShapesHostFrame,
  installFailureCanvasEvidence,
  kFailureEvidenceBudgetMs,
  kFailureEvidenceStepMs,
  kUnavailableCanvasAccount,
  lastDeferralReason,
  readDragProgress,
  readEditorPixelBoundsFromPng,
  readEditorResizePixelBounds,
  scoredFrameIsStable,
  summarizeUnfinishedGpuSubmissions,
  timeSampleOpen,
} = require(path.resolve(process.env.DONNER_PRESENTATION_EVIDENCE));
// The bundle loads this same module, so the timeout it recognizes is the one thrown here.
const { errors } = require("@playwright/test");

const testDirectory = path.dirname(fileURLToPath(import.meta.url));
const scratchRoot = process.env.TEST_TMPDIR ?? tmpdir();

/**
 * A `size` x `size` opaque PNG of `background`, with an optional `square` x `square` block of
 * `fill` at the origin.
 */
function syntheticCapturePng(size, background, square = 0, fill = background) {
  const image = new PNG({ width: size, height: size });
  for (let y = 0; y < size; ++y) {
    for (let x = 0; x < size; ++x) {
      const color = x < square && y < square ? fill : background;
      image.data.set([...color, 255], (y * size + x) * 4);
    }
  }
  return PNG.sync.write(image);
}

/** Read until `accept` holds, at most `attempts` times; the fakes answer immediately. */
async function readUntil(read, accept, attempts) {
  let value;
  for (let attempt = 0; attempt < attempts; ++attempt) {
    value = await read();
    if (accept(value)) return value;
  }
  assert.fail(`no accepted value in ${attempts} reads; last ${JSON.stringify(value)}`);
}

// Fixtures are built offline: the fake pages test only the helpers' retry policy, and a live
// capture can fail on its own, for example when the GPU process is lost mid-capture.
test("editor page capture leaves retries to the outer poll and keeps drags one-shot", async () => {
  const visible = syntheticCapturePng(64, [44, 47, 56], 8, [45, 110, 230]);
  const black = syntheticCapturePng(64, [12, 15, 20]);

  // The baseline poll owns the retry schedule: black, timeout, then visible.
  let shots = 0;
  const baselinePage = {
    screenshot: async (options) => {
      assert.equal(options, undefined);
      ++shots;
      if (shots === 1) {
        return black;
      }
      if (shots === 2) {
        throw new errors.TimeoutError(
          "Timeout 1000ms exceeded\nCall log:\n - taking page screenshot\n - waiting for fonts to load...",
        );
      }
      return visible;
    },
  };
  const observations = [];
  await readUntil(async () => {
    const capture = await captureEditorPage(baselinePage);
    const blue = capture.usable
      ? readEditorPixelBoundsFromPng(capture.png, "basic-blue", { width: 64, height: 64 }, {
        minX: 0,
        minY: 0,
        maxX: 64,
        maxY: 64,
      })
      : null;
    observations.push([shots, capture.usable, blue !== null]);
    return blue?.pixels ?? 0;
  }, (pixels) => pixels > 0, 10);
  assert.equal(shots, 3);
  assert.deepEqual(observations, [
    [1, true, false],
    [2, false, false],
    [3, true, true],
  ]);

  let dragShots = 0;
  const oneShotDragPage = {
    viewportSize: () => ({ width: 64, height: 64 }),
    screenshot: async (options) => {
      assert.equal(options, undefined);
      ++dragShots;
      return black;
    },
  };
  const dragCapture = await readEditorResizePixelBounds(
    oneShotDragPage,
    { x: 0, y: 0, width: 64, height: 64 },
  );
  assert.deepEqual([dragCapture.usableCapture, dragCapture.blue, dragCapture.teal, dragShots], [
    true,
    null,
    null,
    1,
  ]);
  assert.deepEqual(dragCapture.png, black);

  const timedOut = await captureEditorPage({
    screenshot: async () => {
      throw new errors.TimeoutError(
        "Timeout 1000ms exceeded\nCall log:\n - taking page screenshot\n - waiting for fonts to load...\n - fonts loaded",
      );
    },
  });
  assert.deepEqual([timedOut.usable, timedOut.attempts, timedOut.timedOutCaptures], [false, 1, 1]);
  assert.equal(timedOut.png.length, 0);
  assert.deepEqual(timedOut.timeoutStage, {
    takingPageScreenshot: true,
    waitingForFonts: true,
    fontsLoaded: true,
  });

  await assert.rejects(captureEditorPage({
    screenshot: async () => {
      throw new Error("non-timeout screenshot failure");
    },
  }), /non-timeout screenshot failure/);
});

test("scored Firefox frame evidence attributes only stable app frames", async () => {
  const frame = {
    renderedFrames: 60,
    hostFrames: 60,
    acquiredFrames: 59,
    presentedFrames: 59,
    lastAcquired: false,
    lastPresented: false,
  };
  const probe = {
    beforeRead: frame,
    afterRead: frame,
    opaquePixels: 0,
    pngBase64: null,
  };
  assert.equal(scoredFrameIsStable(frame, probe), true);
  assert.equal(
    scoredFrameIsStable(frame, { ...probe, afterRead: { ...frame, renderedFrames: 61 } }),
    false,
  );
  assert.equal(
    scoredFrameIsStable(frame, { ...probe, beforeRead: { ...frame, presentedFrames: 60 } }),
    false,
  );
  assert.equal(scoredFrameIsStable({ ...frame, hostFrames: null }, probe), false);
  assert.equal(scoredFrameIsStable({ ...frame, acquiredFrames: null }, probe), false);
  assert.equal(scoredFrameIsStable(null, probe), false);
  assert.equal(scoredFrameIsStable(frame, null), false);
  assert.equal(await boundFailureDiagnostic(new Promise(() => {}), 10), null);
});

test("canvas diagnosis does not queue after an unavailable state IPC", async () => {
  let pageReads = 0;
  const page = {
    evaluate: async () => {
      ++pageReads;
      return null;
    },
  };
  assert.deepEqual(await diagnoseCanvasAfterState(page, true, false), {
    unavailable: "canvas diagnosis skipped after state IPC unavailable",
  });
  assert.equal(pageReads, 0);
});

test("post-failure WGPU readback stays idle after a successful baseline", async () => {
  let pageReads = 0;
  const page = {
    evaluate: async () => {
      ++pageReads;
      return null;
    },
  };
  assert.equal(await diagnosePostFailureGpuReadback(page, false), null);
  assert.equal(pageReads, 0);
});

test("Basic Shapes capture gate accepts a completed current frame after UI coalescing", () => {
  const state = {
    sampleId: "basic-shapes",
    completedResults: 1,
    presentedAtMs: 11835,
    renderedFrames: 61,
    hostFrames: 61,
    hostPresented: false,
    frameId: 40,
    captureId: 4,
    completedFrameId: 40,
    completedCaptureId: 4,
    completedInputRepresented: true,
  };
  assert.equal(hasPresentedBasicShapesHostFrame(state, 0), true);
  assert.equal(
    hasPresentedBasicShapesHostFrame({ ...state, completedInputRepresented: false }, 0),
    false,
  );
  assert.equal(hasPresentedBasicShapesHostFrame({ ...state, completedCaptureId: 3 }, 0), false);
  assert.equal(hasPresentedBasicShapesHostFrame({ ...state, completedFrameId: 39 }, 0), false);
  assert.equal(hasPresentedBasicShapesHostFrame({ ...state, hostFrames: 60 }, 0), false);
  assert.equal(hasPresentedBasicShapesHostFrame({ ...state, completedResults: 0 }, 0), false);
});

function canvasEvidenceForTest(overrides = {}) {
  const { lateSubmits = 0, newestLateFrame = null, uiVertices = 3940, probe, ...surface } =
    overrides;
  return {
    surface: {
      renderedFrames: 10,
      hostFrames: 10,
      acquiredFrames: 10,
      presentedFrames: 10,
      lastAcquired: true,
      lastPresented: true,
      ...surface,
    },
    uiVertices,
    completedResults: 3,
    presentedAtMs: 100,
    probe: "probe" in overrides
      ? probe ?? null
      : { canvasWorkers: 1, frames: 10, inTaskSubmits: 10, lateSubmits, newestLateFrame },
  };
}

test("canvas frame account clears an editor that drew every frame", () => {
  const clean = canvasEvidenceForTest();
  assert.equal(canvasCaptureImplicatesApplication(clean, clean), null);
  // A frame written late before the reads is not the frame on screen once a newer one presents.
  const olderLateFrame = canvasEvidenceForTest({ lateSubmits: 1, newestLateFrame: 9 });
  assert.equal(canvasCaptureImplicatesApplication(olderLateFrame, olderLateFrame), null);
});

test("canvas frame account implicates the editor for each way it could present nothing", () => {
  const probe = (canvasWorkers, inTaskSubmits) => ({
    canvasWorkers,
    frames: 10,
    inTaskSubmits,
    lateSubmits: 0,
    newestLateFrame: null,
  });
  const cases = [
    [
      canvasEvidenceForTest({ acquiredFrames: null }),
      canvasEvidenceForTest(),
      "the application's frame account is incomplete",
    ],
    [
      canvasEvidenceForTest(),
      canvasEvidenceForTest({ probe: null }),
      "the application's frame account is incomplete",
    ],
    [
      canvasEvidenceForTest({ probe: probe(2, 10) }),
      canvasEvidenceForTest({ probe: probe(2, 10) }),
      "the application's frame account is incomplete",
    ],
    [
      canvasEvidenceForTest({ probe: probe(1, 0) }),
      canvasEvidenceForTest({ probe: probe(1, 0) }),
      "the application's frame account is incomplete",
    ],
    [
      canvasEvidenceForTest(),
      canvasEvidenceForTest({ acquiredFrames: 11 }),
      "a frame acquired the canvas without completing its draw",
    ],
    [
      canvasEvidenceForTest({ lastPresented: false }),
      canvasEvidenceForTest(),
      "the latest host frame did not complete its presentation",
    ],
    [
      canvasEvidenceForTest(),
      canvasEvidenceForTest({ uiVertices: 0 }),
      "the latest host frame recorded no editor UI",
    ],
    [
      canvasEvidenceForTest({ uiVertices: null }),
      canvasEvidenceForTest(),
      "the latest host frame recorded no editor UI",
    ],
    [
      canvasEvidenceForTest({ lateSubmits: 1, newestLateFrame: 10 }),
      canvasEvidenceForTest({ lateSubmits: 1, newestLateFrame: 10 }),
      "the newest canvas frame was written after its acquiring task ended",
    ],
    [
      canvasEvidenceForTest(),
      canvasEvidenceForTest({ lateSubmits: 1 }),
      "a frame wrote to the canvas after its acquiring task ended",
    ],
  ];
  assert.deepEqual(
    cases.map(([before, after]) => canvasCaptureImplicatesApplication(before, after)),
    cases.map(([, , reason]) => reason),
  );
});

// Drives the account path with injected reads, capture and attach; no page is involved.
async function recordCanvasAccountForTest(read, attach = async () => {}) {
  const shot = Buffer.from("capture");
  let captures = 0;
  const attached = [];
  const png = await captureWithCanvasAccount({
    read,
    attach: async (json) => {
      attached.push(json);
      await attach(json);
    },
    boundMs: 50,
  }, async () => {
    ++captures;
    return shot;
  });
  return { png, captures, attached };
}

const kUnavailableAccountRecord = {
  before: kUnavailableCanvasAccount,
  after: kUnavailableCanvasAccount,
  applicationImplication: "the application's frame account is unavailable",
};

test("a frame account read that throws records the account as unavailable", async () => {
  for (
    const read of [
      async () => {
        throw new Error("evaluation failed");
      },
      () => {
        throw new Error("synchronous failure");
      },
    ]
  ) {
    const result = await recordCanvasAccountForTest(read);
    assert.deepEqual([result.png.toString(), result.captures], ["capture", 1]);
    assert.deepEqual(result.attached.map((json) => JSON.parse(json)), [kUnavailableAccountRecord]);
  }
});

test("failure canvas evidence stays within its bound when the page never answers", async () => {
  // Every page and worker call records itself and never settles, so the capture can finish only
  // through its own per-step bounds.
  const calls = [];
  const silent = (name) => (...args) => {
    calls.push([name, ...args.filter((arg) => typeof arg !== "function")]);
    return new Promise(() => {});
  };
  const silentPage = {
    evaluate: silent("page.evaluate"),
    screenshot: silent("page.screenshot"),
    workers: () => [{ evaluate: silent("worker.evaluate") }],
  };
  // The parts of Playwright's test info the evidence writer uses.
  const outputDirectory = mkdtempSync(path.join(scratchRoot, "failure-canvas-evidence-"));
  const testInfo = {
    testId: "failure-canvas-evidence-bound",
    timeout: 30_000,
    outputPath: (name) => path.join(outputDirectory, name),
    attach: async () => {},
  };
  const stepMs = 50;
  const startedAt = Date.now();
  await captureFailureCanvasEvidence(silentPage, testInfo, stepMs);
  const elapsedMs = Date.now() - startedAt;
  // The state read (page and worker together) and the screenshot each wait one bounded step; the
  // readback is skipped because the page did not answer the state read. No call is retried.
  assert.deepEqual(calls, [
    ["worker.evaluate"],
    ["page.evaluate"],
    ["page.screenshot", { timeout: stepMs }],
  ]);
  // The whole capture is bounded: far inside the budget that three full steps would take.
  assert.ok(kFailureEvidenceBudgetMs <= 15_000);
  assert.ok(elapsedMs < kFailureEvidenceBudgetMs, `capture took ${elapsedMs} ms`);
  const recordPath = testInfo.outputPath("failure-canvas-evidence.json");
  const record = JSON.parse(readFileSync(recordPath, "utf8"));
  assert.equal(record.presentation, "timeout");
  assert.deepEqual(record.screenshot, { error: "timeout" });
  assert.deepEqual(record.readback, { skipped: "the page did not answer the state read" });
  // A worker that never answers is read in the state step and recorded as a timeout.
  assert.equal(record.workers.length, 1);
  assert.deepEqual(Object.keys(record.workers[0]).sort(), ["askedAt", "timeout"]);
  assert.equal(record.workers[0].timeout, true);
  assert.equal(typeof record.workers[0].askedAt, "number");
});

/**
 * Capture failure evidence from a page with this state and these worker answers. A function as the
 * state receives the page's own state read and returns its answer.
 */
async function failureRecordForTest(pageState, workerAnswers, gpuSession, sampleOpen) {
  const outputDirectory = mkdtempSync(path.join(scratchRoot, "failure-progress-"));
  const testInfo = {
    testId: "failure-progress",
    timeout: 30_000,
    outputPath: (name) => path.join(outputDirectory, name),
    attach: async () => {},
  };
  const answers = [pageState, { error: "no canvas", pngBase64: null }];
  const page = {
    evaluate: (read) => {
      const answer = answers.shift();
      if (typeof answer === "function") return Promise.resolve(answer(read));
      return answer === null ? new Promise(() => {}) : Promise.resolve(answer);
    },
    screenshot: async () => Buffer.from("screenshot"),
    workers: () =>
      workerAnswers.map((answer) => ({
        evaluate: () => (answer === null ? new Promise(() => {}) : Promise.resolve(answer)),
      })),
  };
  await captureFailureCanvasEvidence(
    page,
    testInfo,
    50,
    undefined,
    undefined,
    gpuSession,
    sampleOpen,
  );
  return JSON.parse(readFileSync(testInfo.outputPath("failure-canvas-evidence.json"), "utf8"));
}

/** The progress summary of \ref failureRecordForTest. */
async function failureProgressForTest(pageState, workerAnswers, gpuSession) {
  const record = await failureRecordForTest(pageState, workerAnswers, gpuSession);
  const { startupStep, gpuProgress, workerAnswers: answered } = record;
  return { startupStep, gpuProgress, workerAnswers: answered };
}

// Page clock origin for the synthetic records, in epoch milliseconds as the bridge reports them.
const kPageOrigin = 1_797_704_319_000;
const at = (pageMs) => kPageOrigin + pageMs;
const kRasterAnswer = {
  gpuOwner: false,
  answeredAt: at(20_349),
  ownerWait: null,
  gpuObjects: null,
  gpuTimeline: null,
};
const ownerAnswer = (gpuTimeline, pendingSubmissions) => ({
  gpuOwner: true,
  answeredAt: at(20_349),
  ownerWait: {},
  gpuObjects: { pendingSubmissions },
  gpuTimeline,
});

test("failure evidence names the submission the browser never finished", async () => {
  // The timeline of a main run whose browser stopped reporting completions during startup.
  const owner = ownerAnswer([
    ["p", 3, at(571), at(14_571), 0],
    ["s", 3, 5, 1, 4, at(5682), at(6883)],
    ["m", 4, 36864, at(5683), at(6884)],
    ["s", 4, 6, 1, 0, at(6932), 0],
    ["s", 3, 6, 1, 6, at(6931), 0],
    ["m", 4, 122880, at(6932), 0],
    ["c", 3, at(9000), "main"],
    ["s", 3, 7, 1, 5, at(16_971), 0],
    ["s", 4, 7, 1, 0, at(16_972), 0],
  ], 4);
  const state = { timeOrigin: kPageOrigin, nowMs: 20_347, frameLoop: { callbacks: 0 } };
  assert.deepEqual(await failureProgressForTest(state, [kRasterAnswer, null, null, owner]), {
    startupStep: "editor shell not built",
    gpuProgress: [{
      answeredAt: 20_349,
      oldestUnfinishedSubmission: { device: 3, serial: 6, submittedAt: 6931, ageMs: 13_418 },
      stalled: true,
      pendingSubmissions: 4,
      unfinishedBeforeTimeline: 0,
      lastCompletionAt: 6884,
      sinceLastCompletionMs: 13_465,
    }],
    workerAnswers: {
      workers: 4,
      unanswered: 2,
      schedulerWorkersThatNeverAnswer: null,
      unexpectedlyUnanswered: null,
    },
  });
});

test("failure evidence names no submission when the browser finished them all", async () => {
  const owner = ownerAnswer([
    ["s", 3, 1, 1, 12, at(700), at(710)],
    ["m", 4, 1024, at(701), at(712)],
    ["s", 3, 2, 1, 12, at(20_300), at(20_309)],
    // A map that failed is not GPU work the browser still owes.
    ["m", 4, 1024, at(20_301), 0],
  ], 0);
  const state = {
    timeOrigin: kPageOrigin,
    nowMs: 20_347,
    frameLoop: { callbacks: 800 },
    firstFramePresented: true,
    schedulerStartup: { requestedWorkers: 2, workerCount: 2 },
  };
  const healthy = await failureProgressForTest(state, [kRasterAnswer, null, owner, null]);
  assert.deepEqual(healthy, {
    startupStep: "first frame presented",
    gpuProgress: [{
      answeredAt: 20_349,
      oldestUnfinishedSubmission: null,
      stalled: false,
      pendingSubmissions: 0,
      unfinishedBeforeTimeline: 0,
      lastCompletionAt: 20_309,
      sinceLastCompletionMs: 40,
    }],
    workerAnswers: {
      workers: 4,
      unanswered: 2,
      schedulerWorkersThatNeverAnswer: 2,
      unexpectedlyUnanswered: 0,
    },
  });
  // A third silent worker is one that should have answered.
  const blocked = await failureProgressForTest(state, [null, null, owner, null]);
  assert.equal(blocked.workerAnswers.unexpectedlyUnanswered, 1);
});

test("failure evidence calls completions stalled only while none arrives", async () => {
  const state = { timeOrigin: kPageOrigin, nowMs: 20_347 };
  const stalled = async (timeline) => {
    const { gpuProgress } = await failureProgressForTest(state, [ownerAnswer(timeline, 1)]);
    return gpuProgress[0].stalled;
  };
  // Ordinary drawing: the newest frame is in flight.
  assert.equal(
    await stalled([["s", 3, 1, 1, 4, at(20_330), at(20_340)], ["s", 3, 2, 1, 4, at(20_346), 0]]),
    false,
  );
  // An idle editor's first frame in a long time.
  assert.equal(
    await stalled([["s", 3, 1, 1, 4, at(900), at(910)], ["s", 3, 2, 1, 4, at(20_346), 0]]),
    false,
  );
  // One submission is late, but the browser still reports others.
  assert.equal(
    await stalled([["s", 3, 1, 1, 4, at(900), 0], ["s", 4, 1, 1, 4, at(20_300), at(20_310)]]),
    false,
  );
  // Both bounds are 5 s: the submission's age, and the time since anything finished.
  assert.equal(await stalled([["s", 3, 1, 1, 4, at(15_350), 0]]), false);
  assert.equal(await stalled([["s", 3, 1, 1, 4, at(15_349), 0]]), true);
  const lateWithCompletionAt = (finishedAt) =>
    stalled([["s", 3, 1, 1, 4, at(900), 0], ["s", 4, 1, 1, 4, at(800), at(finishedAt)]]);
  assert.equal(await lateWithCompletionAt(15_350), false);
  assert.equal(await lateWithCompletionAt(15_349), true);
});

test("failure evidence does not call a lost device's unreported work a stall", async () => {
  const owner = ownerAnswer([["s", 3, 1, 1, 4, at(900), 0]], 1);
  const progressWithTrace = async (traceLines) => {
    const state = { timeOrigin: kPageOrigin, nowMs: 20_347 };
    const { gpuProgress } = await failureProgressForTest(state, [owner], {
      traceLines,
      acquireLines: [],
    });
    return gpuProgress[0];
  };
  const trace = "[Geode/browser/gpu-trace] step=device";
  const lost = await progressWithTrace([`${trace} outcome=lost reason=unknown`]);
  assert.equal(lost.stalled, null);
  assert.equal(lost.oldestUnfinishedSubmission.serial, 1);
  // Every armed case keeps a GPU session, so one without a loss must still be judged.
  assert.equal((await progressWithTrace([`${trace} outcome=ready`])).stalled, true);
  assert.equal((await progressWithTrace([])).stalled, true);
});

test("failure evidence keeps one clock when only the GPU owner answers", async () => {
  const owner = ownerAnswer(
    [["s", 3, 1, 1, 4, at(900), at(910)], ["s", 3, 2, 1, 4, at(1000), 0]],
    1,
  );
  const { startupStep, gpuProgress, workerAnswers } = await failureProgressForTest(null, [owner]);
  assert.equal(startupStep, null);
  assert.equal(workerAnswers.schedulerWorkersThatNeverAnswer, null);
  assert.deepEqual(gpuProgress, [{
    answeredAt: at(20_349),
    oldestUnfinishedSubmission: { device: 3, serial: 2, submittedAt: at(1000), ageMs: 19_349 },
    stalled: true,
    pendingSubmissions: 1,
    unfinishedBeforeTimeline: 0,
    lastCompletionAt: at(910),
    sinceLastCompletionMs: 19_439,
  }]);
});

test("failure evidence says when the oldest unfinished submission left the timeline", async () => {
  const state = {
    timeOrigin: kPageOrigin,
    nowMs: 20_347,
    frameLoop: { callbacks: 3 },
    schedulerStartup: { requestedWorkers: 2, workerCount: 2 },
  };
  const owner = ownerAnswer([["s", 3, 1500, 1, 4, at(20_000), 0]], 3);
  const { startupStep, gpuProgress } = await failureProgressForTest(state, [owner]);
  assert.equal(startupStep, "a frame drawn, none reported presented");
  assert.equal(gpuProgress[0].oldestUnfinishedSubmission.serial, 1500);
  assert.equal(gpuProgress[0].stalled, false);
  assert.equal(gpuProgress[0].unfinishedBeforeTimeline, 2);
  assert.equal(gpuProgress[0].lastCompletionAt, null);
  assert.equal(gpuProgress[0].sinceLastCompletionMs, null);
  const unstarted = { ...state, frameLoop: { callbacks: 0 } };
  assert.equal(
    (await failureProgressForTest(unstarted, [owner])).startupStep,
    "editor shell built, no frame drawn",
  );
});

test("failure evidence puts a sample click and its wait on the editor's activation clock", async () => {
  const sampleOpen = { clickSentAt: at(2900), clickReturnedAt: at(3520), waitEndedAt: at(4521) };
  const activeSample = { sampleId: "basic-shapes", activatedAtMs: 3529 };
  const canvasSample = { id: "basic-shapes" };
  const state = { timeOrigin: kPageOrigin, nowMs: 20_347, activeSample, canvasSample };
  const answered = await failureRecordForTest(state, [], undefined, sampleOpen);
  assert.deepEqual(answered.sampleOpen, {
    clickSentAt: 2900,
    clickReturnedAt: 3520,
    waitEndedAt: 4521,
    activeSample,
    canvasSample,
  });
  // Without the page's clock origin the times stay on Node's clock.
  const silent = await failureRecordForTest(null, [], undefined, sampleOpen);
  assert.deepEqual(silent.sampleOpen, { ...sampleOpen, activeSample: null, canvasSample: null });
  assert.equal("sampleOpen" in await failureRecordForTest(state, []), false);
});

test("failure evidence tells an opened sample from one the canvas does not show", async () => {
  const activeSample = { sampleId: "basic-shapes", activatedAtMs: 3529 };
  const canvasWith = (attributes) => ({ getAttribute: (name) => attributes[name] ?? null });
  const sampleOpenOn = async (canvas) => {
    const readState = (read) =>
      vm.runInNewContext(`(${read})()`, {
        window: { __donnerActiveSampleStats: activeSample },
        document: { querySelector: (selector) => (selector === "canvas#canvas" ? canvas : null) },
        performance: { timeOrigin: kPageOrigin, now: () => 20_347 },
      });
    const sampleOpen = { clickSentAt: at(2900) };
    return (await failureRecordForTest(readState, [], undefined, sampleOpen)).sampleOpen;
  };
  const recorded = { clickSentAt: 2900, activeSample };
  assert.deepEqual(
    await sampleOpenOn(canvasWith({ "data-active-sample-id": "basic-shapes" })),
    { ...recorded, canvasSample: { id: "basic-shapes" } },
  );
  assert.deepEqual(await sampleOpenOn(canvasWith({})), { ...recorded, canvasSample: { id: null } });
  assert.deepEqual(
    await sampleOpenOn(null),
    { ...recorded, canvasSample: { error: "no canvas#canvas" } },
  );
});

test("timing a sample open starts the wait after the click and keeps its failure", async () => {
  const steps = [];
  const failure = new Error("the sample did not open");
  await assert.rejects(
    timeSampleOpen(
      { testId: "sample-open-order" },
      async () => {
        steps.push("click sent");
        await Promise.resolve();
        steps.push("click returned");
      },
      async () => {
        steps.push("wait");
        throw failure;
      },
    ),
    failure,
  );
  assert.deepEqual(steps, ["click sent", "click returned", "wait"]);
});

/**
 * Time one sample open and run the installed hook after the case, on a fake clock. Returns the
 * sample open records that the hook printed, by prefix, and the files in the case's output folder.
 */
async function sampleOpenReports(t, { clickMs, waitMs, evaluate, status = "passed", outputPath }) {
  t.mock.timers.enable({ apis: ["Date", "setTimeout"], now: at(2900) });
  const lines = [];
  t.mock.method(console, "log", (line) => lines.push(line));
  const outputDirectory = mkdtempSync(path.join(scratchRoot, "sample-open-"));
  const testInfo = {
    testId: "sample-open-report",
    status,
    expectedStatus: "passed",
    timeout: 30_000,
    errors: [],
    outputPath: outputPath ?? ((name) => path.join(outputDirectory, name)),
    attach: async () => {},
  };
  let afterCase;
  installFailureCanvasEvidence({
    beforeEach: () => {},
    afterEach: (hook) => {
      afterCase = hook;
    },
    info: () => testInfo,
  });
  const page = {
    on: () => {},
    evaluate,
    screenshot: async () => Buffer.from("screenshot"),
    workers: () => [],
  };
  armFailureCanvasEvidence(page, testInfo);
  await timeSampleOpen(
    testInfo,
    async () => t.mock.timers.tick(clickMs),
    async () => t.mock.timers.tick(waitMs),
  );
  const finished = afterCase();
  // A page that answers does so before the clock reaches the bound of the read.
  await new Promise(setImmediate);
  t.mock.timers.tick(kFailureEvidenceStepMs);
  await finished;
  const printed = (prefix) =>
    lines.filter((line) => line.startsWith(prefix))
      .map((line) => JSON.parse(line.slice(prefix.length)));
  return {
    slow: printed("slow-sample-open "),
    failure: printed("failure-sample-open "),
    files: Object.fromEntries(
      readdirSync(outputDirectory).filter((name) => name.endsWith(".json"))
        .map((name) => [name, JSON.parse(readFileSync(path.join(outputDirectory, name), "utf8"))]),
    ),
  };
}

const kOpenedSample = {
  activeSample: { sampleId: "basic-shapes", activatedAtMs: 3529 },
  canvasSample: { id: "basic-shapes" },
};
const openedSamplePage = async () => ({ timeOrigin: kPageOrigin, ...kOpenedSample });

test("a passed case prints and keeps a sample open that was slow", async (t) => {
  for (const [clickMs, waitMs] of [[1, 1000], [1000, 1]]) {
    await t.test(`click ${clickMs} ms, wait ${waitMs} ms`, async (t) => {
      const record = {
        clickSentAt: 2900,
        clickReturnedAt: 2900 + clickMs,
        waitEndedAt: 2900 + clickMs + waitMs,
        ...kOpenedSample,
      };
      assert.deepEqual(
        await sampleOpenReports(t, { clickMs, waitMs, evaluate: openedSamplePage }),
        { slow: [record], failure: [], files: { "slow-sample-open.json": record } },
      );
    });
  }
});

test("a passed case neither reports nor reads the page for a fast sample open", async (t) => {
  let reads = 0;
  const evaluate = async () => ++reads;
  assert.deepEqual(
    await sampleOpenReports(t, { clickMs: 400, waitMs: 600, evaluate }),
    { slow: [], failure: [], files: {} },
  );
  assert.equal(reads, 0);
});

test("a page that cannot answer keeps a slow sample open from failing its case", async (t) => {
  const answers = {
    "never answers": () => new Promise(() => {}),
    "is closed": () => Promise.reject(new Error("the page is closed")),
  };
  for (const [name, evaluate] of Object.entries(answers)) {
    await t.test(`a page that ${name}`, async (t) => {
      const record = {
        clickSentAt: at(2900),
        clickReturnedAt: at(3400),
        waitEndedAt: at(3901),
        activeSample: null,
        canvasSample: null,
      };
      assert.deepEqual(
        await sampleOpenReports(t, { clickMs: 500, waitMs: 501, evaluate }),
        { slow: [record], failure: [], files: { "slow-sample-open.json": record } },
      );
    });
  }
});

test("a slow sample open that cannot be written does not fail its case", async (t) => {
  const errors = t.mock.method(console, "error", () => {});
  const outputPaths = {
    "no output folder": () => {
      throw new Error("no output folder");
    },
    "a folder that is missing": (name) => path.join(scratchRoot, "missing", name),
  };
  for (const [name, outputPath] of Object.entries(outputPaths)) {
    await t.test(name, async (t) => {
      const before = errors.mock.callCount();
      const { slow, files } = await sampleOpenReports(t, {
        clickMs: 500,
        waitMs: 501,
        evaluate: openedSamplePage,
        outputPath,
      });
      assert.equal(slow.length, 1);
      assert.deepEqual(files, {});
      assert.equal(errors.mock.callCount(), before + 1);
    });
  }
});

test("a failed case keeps its slow sample open only in the failure evidence", async (t) => {
  const answers = [await openedSamplePage(), { error: "no canvas", pngBase64: null }];
  const { slow, failure, files } = await sampleOpenReports(t, {
    clickMs: 500,
    waitMs: 501,
    evaluate: async () => answers.shift(),
    status: "failed",
  });
  const record = {
    clickSentAt: 2900,
    clickReturnedAt: 3400,
    waitEndedAt: 3901,
    ...kOpenedSample,
  };
  assert.deepEqual({ slow, failure }, { slow: [], failure: [record] });
  assert.deepEqual(Object.keys(files), ["failure-canvas-evidence.json"]);
  assert.deepEqual(files["failure-canvas-evidence.json"].sampleOpen, record);
});

test("a frame account read that never settles records the account as unavailable", async () => {
  const result = await recordCanvasAccountForTest(() => new Promise(() => {}));
  assert.deepEqual([result.png.toString(), result.captures], ["capture", 1]);
  assert.deepEqual(result.attached.map((json) => JSON.parse(json)), [kUnavailableAccountRecord]);
});

test("a frame account attach that fails or never settles still returns the capture", async () => {
  const clean = canvasEvidenceForTest();
  const attaches = [
    async () => {
      throw new Error("attach failed");
    },
    () => new Promise(() => {}),
  ];
  for (const attach of attaches) {
    const result = await recordCanvasAccountForTest(async () => clean, attach);
    assert.deepEqual([result.png.toString(), result.captures, result.attached.length], [
      "capture",
      1,
      1,
    ]);
    assert.equal(JSON.parse(result.attached[0]).applicationImplication, null);
  }
});

// The Chromium golden that the spec's overlay cases compare against.
const kOverlayGolden = path.join(
  testDirectory,
  "browser-presentation-regression.spec.ts-snapshots",
  "basic-shapes-compositor-tile-overlay-darwin.png",
);

test("native overlay pixelmatch retains a one-pixel artwork regression", () => {
  const baseline = readFileSync(kOverlayGolden);
  const outputDir = path.join(
    mkdtempSync(path.join(process.env.TEST_UNDECLARED_OUTPUTS_DIR ?? scratchRoot, "overlay-")),
    "overlay-native-guard",
  );
  const hostileEnvironment = {
    ...process.env,
    GTEST_FILTER: "NoSuchSuite.NoSuchCase",
    GTEST_REPEAT: "0",
    GTEST_TOTAL_SHARDS: "4",
    GTEST_SHARD_INDEX: "3",
    GTEST_LIST_TESTS: "1",
    GTEST_OUTPUT: "json:stale.json",
    TESTBRIDGE_TEST_ONLY: "NoSuchSuite.NoSuchCase",
    UPDATE_GOLDEN_IMAGES_DIR: outputDir,
  };
  assert.equal(
    compareOverlayBitmap(baseline, kOverlayGolden, outputDir, hostileEnvironment).matched,
    true,
  );

  const oneChannel = PNG.sync.read(baseline);
  const roundedOffset = (274 * oneChannel.width + 279) * 4 + 1;
  oneChannel.data[roundedOffset] += 1;
  const accepted = compareOverlayBitmap(
    PNG.sync.write(oneChannel),
    kOverlayGolden,
    outputDir,
    hostileEnvironment,
  );
  assert.equal(accepted.matched, true, accepted.detail);

  oneChannel.data[roundedOffset] += 1;
  const rejected = compareOverlayBitmap(
    PNG.sync.write(oneChannel),
    kOverlayGolden,
    outputDir,
    hostileEnvironment,
  );
  assert.equal(rejected.matched, false, rejected.detail);
  assert.ok([rejected.failureActual, rejected.failureExpected, rejected.diff].every(existsSync));

  const greenPolygon = PNG.sync.read(baseline);
  const greenOffset = (90 * greenPolygon.width + 500) * 4 + 1;
  greenPolygon.data[greenOffset] += 1;
  const greenAccepted = compareOverlayBitmap(
    PNG.sync.write(greenPolygon),
    kOverlayGolden,
    outputDir,
    hostileEnvironment,
  );
  assert.equal(greenAccepted.matched, true, greenAccepted.detail);

  const oppositeChannels = PNG.sync.read(baseline);
  const oppositeOffset = (39 * oppositeChannels.width + 288) * 4;
  oppositeChannels.data[oppositeOffset + 1] += 1;
  oppositeChannels.data[oppositeOffset + 2] -= 1;
  const oppositeAccepted = compareOverlayBitmap(
    PNG.sync.write(oppositeChannels),
    kOverlayGolden,
    outputDir,
    hostileEnvironment,
  );
  assert.equal(oppositeAccepted.matched, true, oppositeAccepted.detail);

  greenPolygon.data[greenOffset] += 1;
  const greenRejectedDir = path.join(outputDir, "green-2lsb");
  const greenRejected = compareOverlayBitmap(
    PNG.sync.write(greenPolygon),
    kOverlayGolden,
    greenRejectedDir,
    hostileEnvironment,
  );
  assert.equal(greenRejected.matched, false, greenRejected.detail);
  assert.ok(
    [greenRejected.failureActual, greenRejected.failureExpected, greenRejected.diff].every(
      existsSync,
    ),
  );

  const changed = PNG.sync.read(baseline);
  const artworkOffset = (80 * changed.width + 100) * 4;
  changed.data.set([255, 0, 0, 255], artworkOffset);
  const comparison = compareOverlayBitmap(
    PNG.sync.write(changed),
    kOverlayGolden,
    outputDir,
    hostileEnvironment,
  );
  assert.equal(comparison.matched, false, comparison.detail);
  assert.ok(
    [comparison.failureActual, comparison.failureExpected, comparison.diff].every(existsSync),
  );
});

const kIncompleteComparators = writeIncompleteComparators(
  mkdtempSync(path.join(scratchRoot, "incomplete-comparator-")),
);

for (const { behavior, comparator, expectedError } of kIncompleteComparators) {
  test(`overlay comparison fails when its comparator ${behavior}`, () => {
    const outputDir = mkdtempSync(
      path.join(process.env.TEST_UNDECLARED_OUTPUTS_DIR ?? scratchRoot, "overlay-incomplete-"),
    );
    const caller = writeCallerProtocolFiles(outputDir);
    // A completed report from an earlier run must not stand in for this one.
    writeFileSync(path.join(outputDir, "gtest-result.json"), JSON.stringify(kCompletedReport));
    const environment = {
      ...process.env,
      ...caller.settings,
      GTEST_OUTPUT: `json:${caller.report}`,
      DONNER_BROWSER_GOLDEN_COMPARE: comparator,
    };
    const captured = readFileSync(kOverlayGolden);
    assert.throws(
      () => compareOverlayBitmap(captured, kOverlayGolden, outputDir, environment),
      expectedError,
    );
    assertCallerProtocolFilesUnchanged(caller.files);
  });
}

test("zoom camera completion accepts retained scenes but rejects failed presentation", () => {
  const state = {
    queue: { captureId: 14, inputRepresented: false, viewportZoom: 3.375 },
    viewport: { zoom: 3.375 },
    host: { lastSurfacePresented: true },
  };
  assert.equal(completedFrameMatchesCamera(state), true);
  assert.equal(
    completedFrameMatchesCamera({ ...state, host: { lastSurfacePresented: false } }),
    false,
  );
  assert.equal(completedFrameMatchesCamera({ ...state, viewport: { zoom: 5.0625 } }), false);
  assert.equal(
    completedFrameMatchesCamera({ ...state, queue: { ...state.queue, deviceLost: true } }),
    false,
  );
  assert.equal(
    completedFrameMatchesCamera({ ...state, queue: { ...state.queue, captureId: 0 } }),
    false,
  );
});

test("pre-capture gate reads only published frame state", () => {
  const scope = {
    __donnerActiveSampleStats: { sampleId: "basic-shapes" },
    __donnerWorkerStats: { completedResults: 2, presentedAtMs: 3 },
    __donnerMainLoopRenderedFrames: 7,
    __donnerHostFrameTiming: { frames: 7, lastSurfacePresented: true },
    __donnerOverlayStats: { frameId: 12, captureId: 4 },
    __donnerPresentationQueueStats: { frameId: 12, captureId: 4, inputRepresented: true },
    get document() { throw new Error("DOM observation before capture"); },
    getComputedStyle() { throw new Error("style observation before capture"); },
  };
  assert.deepEqual(basicShapesGateState(scope), {
    sampleId: "basic-shapes", completedResults: 2, presentedAtMs: 3, renderedFrames: 7,
    hostFrames: 7, hostPresented: true, frameId: 12, captureId: 4, completedFrameId: 12,
    completedCaptureId: 4, completedInputRepresented: true,
  });
});

test("readback completion distinguishes a failed request from old successful pixels", () => {
  const scope = {
    __donnerWgpuReadbackRequested: 2, __donnerWgpuReadbackCompleted: 2,
    __donnerWgpuReadbackStats: { request: 1 }, __donnerWgpuReadbackLastFailedRequest: 2,
    __donnerWgpuReadbackCaptureFailures: 1,
  };
  const failed = wgpuDiagnosticOutcome(scope);
  assert.equal(failed.completed, 2);
  assert.equal(failed.successfulRequest, 1);
  assert.equal(hasSuccessfulDiagnosticRequest(failed, 2), false);
  scope.__donnerWgpuReadbackRequested = scope.__donnerWgpuReadbackCompleted = 3;
  scope.__donnerWgpuReadbackStats = { request: 3 };
  const recovered = wgpuDiagnosticOutcome(scope);
  assert.equal(hasSuccessfulDiagnosticRequest(recovered, 3), true);
  assert.equal(hasSuccessfulDiagnosticRequest(recovered, 4), false);
});

test("comparePngBuffers delegates buffer equality to the native pixelmatch comparator", () => {
  const outputDir = mkdtempSync(
    path.join(process.env.TEST_UNDECLARED_OUTPUTS_DIR ?? scratchRoot, "png-buffer-compare-"),
  );
  const golden = readFileSync(kOverlayGolden);
  const identical = comparePngBuffers(golden, golden, outputDir);
  assert.equal(identical.matched, true);
  const changed = PNG.sync.read(golden);
  changed.data.set([255, 0, 0, 255], (80 * changed.width + 100) * 4);
  const different = comparePngBuffers(PNG.sync.write(changed), golden, outputDir);
  assert.equal(different.matched, false, different.detail);
});

test("cropLocalCssPng crops clip-local CSS regions independently of viewport origin", () => {
  // Simulate a 2x HiDPI clipped screenshot whose viewport origin is non-zero (x=260, y=48).
  const full = new PNG({ width: 400, height: 300 });
  for (let y = 0; y < full.height; ++y) {
    for (let x = 0; x < full.width; ++x) {
      const offset = (y * full.width + x) * 4;
      full.data[offset] = x >= 80 && x < 110 && y >= 80 && y < 104 ? 220 : 10;
      full.data[offset + 1] = 20;
      full.data[offset + 2] = 30;
      full.data[offset + 3] = 255;
    }
  }
  const png = PNG.sync.write(full);
  const clipWithViewportOffset = { x: 260, y: 48, width: 200, height: 150 };
  const cropped = PNG.sync.read(
    cropLocalCssPng(png, clipWithViewportOffset, { x: 40, y: 40, width: 15, height: 12 }),
  );
  assert.equal(cropped.width, 30);
  assert.equal(cropped.height, 24);
  assert.equal(cropped.data[0], 220);
  assert.throws(
    () => cropLocalCssPng(png, clipWithViewportOffset, { x: -1, y: 0, width: 10, height: 10 }),
    /outside the captured screenshot/,
  );
});

function dragProgressForTest(overrides = {}) {
  return {
    pageTimeOrigin: kPageOrigin,
    pageMs: 2_000,
    pointerMoves: 2,
    lastPointerMoveAtMs: 1_000,
    renderedFrames: 209,
    callbacks: 265,
    lastFrameAtMs: 1_900,
    heldDragDeferrals: 13,
    coalescedFrames: 13,
    framesInFlight: 0,
    submissionLimit: 1,
    admission: 0,
    deviceLost: false,
    timeoutSerial: 0,
    timeoutAgeMs: 0,
    oldestSerial: 0,
    submittedSerial: 42,
    deviceCompletedSerial: 42,
    lastPresentationTimelineAtMs: 1_900,
    lastNonReadyTimelineAdmission: null,
    frameAdmission: {
      scheduledAttempts: 300,
      eventAttempts: 4,
      scheduledIdle: 91,
      eventIdle: 0,
      scheduledRendered: 205,
      eventRendered: 4,
      blockedByFrame: 0,
      blockedByGpu: 0,
      eventDeferrals: 0,
    },
    ...overrides,
  };
}

test(
  "readDragProgress reads existing pointer, frame-loop, deferral and timeline state",
  async () => {
    const win = {
      __donnerPointerMoves: { count: 4, lastAtMs: 1200.5 },
      __donnerMainLoopRenderedFrames: 209,
      __donnerFrameLoopStats: { callbacks: 265, lastFrameAtMs: 1180 },
      __donnerPresentationQueueStats: {
        heldDragSubmissionDeferrals: 13,
        coalescedFrames: 13,
        framesInFlight: 1,
        submissionLimit: 1,
        admission: 1,
        deviceLost: false,
        timeoutSerial: 0,
        timeoutAgeMs: 0,
        oldestSerial: 42,
        submittedSerial: 42,
        deviceCompletedSerial: 41,
      },
      __donnerPresentationTimeline: [
        [1000, 0, 0, 40, 40, 0],
        [1100, 1, 1, 41, 42, 42],
        [1180, 0, 0, 42, 42, 0],
      ],
      __donnerFrameAdmissionStats: {
        scheduledAttempts: 300,
        eventAttempts: 4,
        scheduledIdle: 91,
        eventIdle: 0,
        scheduledRendered: 205,
        eventRendered: 4,
        blockedByFrame: 0,
        blockedByGpu: 0,
        eventDeferrals: 0,
      },
    };
    // A browser sends a copy of the result, so the copy has the prototypes of the test.
    const evaluateIn = (scope, nowMs) => ({
      evaluate: (fn) =>
        Promise.resolve(
          structuredClone(
            vm.runInNewContext(`(${fn.toString()})()`, {
              window: scope,
              performance: { timeOrigin: kPageOrigin, now: () => nowMs },
            }),
          ),
        ),
    });

    assert.deepEqual(await readDragProgress(evaluateIn(win, 1250)), {
      pageTimeOrigin: kPageOrigin,
      pageMs: 1250,
      pointerMoves: 4,
      lastPointerMoveAtMs: 1200.5,
      renderedFrames: 209,
      callbacks: 265,
      lastFrameAtMs: 1180,
      heldDragDeferrals: 13,
      coalescedFrames: 13,
      framesInFlight: 1,
      submissionLimit: 1,
      admission: 1,
      deviceLost: false,
      timeoutSerial: 0,
      timeoutAgeMs: 0,
      oldestSerial: 42,
      submittedSerial: 42,
      deviceCompletedSerial: 41,
      lastPresentationTimelineAtMs: 1180,
      lastNonReadyTimelineAdmission: {
        atMs: 1100,
        admission: 1,
        framesInFlight: 1,
        oldestSerial: 42,
      },
      frameAdmission: win.__donnerFrameAdmissionStats,
    });

    const empty = await readDragProgress(evaluateIn({}, 50));
    assert.equal(empty.renderedFrames, 0);
    assert.equal(empty.pointerMoves, null);
    assert.equal(empty.callbacks, null);
    assert.equal(empty.heldDragDeferrals, null);
    assert.equal(empty.lastPresentationTimelineAtMs, null);
    assert.equal(empty.lastNonReadyTimelineAdmission, null);
    assert.equal(empty.frameAdmission, null);
  },
);

test("lastDeferralReason names the cause of the latest deferral from read-only stats", () => {
  const base = dragProgressForTest({ heldDragDeferrals: 0, coalescedFrames: 0 });
  assert.equal(lastDeferralReason(base, null), "unavailable");
  assert.equal(lastDeferralReason(base, dragProgressForTest({ deviceLost: true })), "device-lost");
  assert.equal(
    lastDeferralReason(base, dragProgressForTest({ admission: 2 })),
    "submission-timed-out",
  );
  assert.equal(
    lastDeferralReason(base, dragProgressForTest({ admission: 1, submissionLimit: 1 })),
    "held-drag-submission-limit",
  );
  assert.equal(
    lastDeferralReason(
      base,
      dragProgressForTest({ admission: 1, submissionLimit: 3, heldDragDeferrals: 0 }),
    ),
    "submission-limit",
  );
  assert.equal(
    lastDeferralReason(
      base,
      dragProgressForTest({
        heldDragDeferrals: 0,
        coalescedFrames: 0,
        frameAdmission: { ...base.frameAdmission, blockedByFrame: 1 },
      }),
    ),
    "frame-callback-blocked-by-frame",
  );
  assert.equal(
    lastDeferralReason(
      base,
      dragProgressForTest({
        heldDragDeferrals: 0,
        coalescedFrames: 0,
        frameAdmission: { ...base.frameAdmission, blockedByGpu: 1 },
      }),
    ),
    "frame-callback-blocked-by-gpu",
  );
  assert.equal(
    lastDeferralReason(
      base,
      dragProgressForTest({
        heldDragDeferrals: 0,
        coalescedFrames: 0,
        frameAdmission: { ...base.frameAdmission, eventDeferrals: 1 },
      }),
    ),
    "event-frame-deferred",
  );
  assert.equal(
    lastDeferralReason(base, dragProgressForTest({ heldDragDeferrals: 1, coalescedFrames: 1 })),
    "held-drag-submission-limit",
  );
  assert.equal(
    lastDeferralReason(base, dragProgressForTest({ heldDragDeferrals: 0, coalescedFrames: 1 })),
    "submission-limit",
  );
  const priorBase = dragProgressForTest();
  assert.equal(
    lastDeferralReason(
      priorBase,
      dragProgressForTest({
        lastNonReadyTimelineAdmission: {
          atMs: 1200,
          admission: 2,
          framesInFlight: 1,
          oldestSerial: 42,
        },
      }),
    ),
    "prior-submission-timed-out",
  );
  assert.equal(
    lastDeferralReason(
      priorBase,
      dragProgressForTest({
        lastNonReadyTimelineAdmission: {
          atMs: 1200,
          admission: 1,
          framesInFlight: 1,
          oldestSerial: 42,
        },
      }),
    ),
    "prior-held-drag-submission-limit",
  );
  assert.equal(lastDeferralReason(base, base), "none");
});

test("summarizeUnfinishedGpuSubmissions reports total pending count and oldest age", () => {
  assert.deepEqual(summarizeUnfinishedGpuSubmissions([]), {
    pendingSubmissions: null,
    oldestAgeMs: null,
    oldestSerial: null,
    oldestDevice: null,
    unfinishedBeforeTimeline: null,
    sinceLastCompletionMs: null,
    stalled: null,
  });

  assert.deepEqual(
    summarizeUnfinishedGpuSubmissions([{
      answeredAt: 5_000,
      oldestUnfinishedSubmission: null,
      stalled: false,
      pendingSubmissions: 0,
      unfinishedBeforeTimeline: 0,
      lastCompletionAt: 4_950,
      sinceLastCompletionMs: 50,
    }]),
    {
      pendingSubmissions: 0,
      oldestAgeMs: null,
      oldestSerial: null,
      oldestDevice: null,
      unfinishedBeforeTimeline: 0,
      sinceLastCompletionMs: 50,
      stalled: false,
    },
  );

  assert.deepEqual(
    summarizeUnfinishedGpuSubmissions([
      {
        answeredAt: 10_000,
        oldestUnfinishedSubmission: { device: 3, serial: 9, submittedAt: 8_000, ageMs: 2_000 },
        stalled: false,
        pendingSubmissions: 1,
        unfinishedBeforeTimeline: 0,
        lastCompletionAt: 7_500,
        sinceLastCompletionMs: 2_500,
      },
      {
        answeredAt: 10_000,
        oldestUnfinishedSubmission: { device: 4, serial: 6, submittedAt: 3_800, ageMs: 6_200 },
        stalled: true,
        pendingSubmissions: 2,
        unfinishedBeforeTimeline: 1,
        lastCompletionAt: 8_800,
        sinceLastCompletionMs: 1_200,
      },
    ]),
    {
      pendingSubmissions: 3,
      oldestAgeMs: 6_200,
      oldestSerial: 6,
      oldestDevice: 4,
      unfinishedBeforeTimeline: 1,
      sinceLastCompletionMs: 1_200,
      stalled: true,
    },
  );
});

test(
  "collectSplashStepFrameFailureReport distinguishes missing pointer moves, GPU deferrals, hangs",
  async () => {
    const before = dragProgressForTest();
    const fakePage = (afterProgress, workerAnswers) => ({
      evaluate: () =>
        afterProgress === null ? new Promise(() => {}) : Promise.resolve(afterProgress),
      workers: () =>
        workerAnswers.map((answer) => ({
          evaluate: () => (answer === null ? new Promise(() => {}) : Promise.resolve(answer)),
        })),
    });
    const idleOwner = {
      gpuOwner: true,
      answeredAt: at(10_000),
      ownerWait: {},
      gpuObjects: { pendingSubmissions: 0 },
      gpuTimeline: [["s", 3, 42, 1, 8, at(1_890), at(1_898)]],
    };

    // Pointer move never reached the page while rAF callbacks kept ticking.
    const noMoveAfter = dragProgressForTest({
      pageMs: 10_000,
      callbacks: 523,
      lastPresentationTimelineAtMs: 9_980,
      lastNonReadyTimelineAdmission: {
        atMs: 1_500,
        admission: 1,
        framesInFlight: 1,
        oldestSerial: 41,
      },
    });
    const noMoveReport = await collectSplashStepFrameFailureReport(
      fakePage(noMoveAfter, [kRasterAnswer, idleOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 5, progress: noMoveAfter }],
        sinceWaitStart: () => 8_010,
        stepMs: 50,
      },
    );
    assert.equal(noMoveReport.state, "pointer-move-not-received");
    assert.deepEqual(noMoveReport.pointerEvent, {
      received: false,
      countBefore: 2,
      countAtFailure: 2,
      lastAtMsBefore: 1_000,
      lastAtMsAtFailure: 1_000,
    });
    assert.equal(noMoveReport.lastDeferralReason, "prior-held-drag-submission-limit");
    assert.equal(noMoveReport.unfinishedGpuSubmissions.pendingSubmissions, 0);
    assert.equal(noMoveReport.unfinishedGpuSubmissions.oldestAgeMs, null);
    assert.deepEqual(noMoveReport.counters, {
      before: {
        renderedFrames: 209,
        callbacks: 265,
        heldDragSubmissionDeferrals: 13,
        coalescedFrames: 13,
      },
      atFailure: {
        renderedFrames: 209,
        callbacks: 523,
        heldDragSubmissionDeferrals: 13,
        coalescedFrames: 13,
      },
    });
    const summary = formatSplashStepFrameFailureSummary(noMoveReport);
    assert.match(summary, /state=pointer-move-not-received/);
    assert.match(summary, /lastDeferralReason=prior-held-drag-submission-limit/);
    assert.match(summary, /"heldDragSubmissionDeferrals":13/);

    // Pointer move arrived, and a held-drag GPU submission remained unfinished past the stall bound.
    const stalledOwner = {
      gpuOwner: true,
      answeredAt: at(10_000),
      ownerWait: {},
      gpuObjects: { pendingSubmissions: 1 },
      gpuTimeline: [
        ["s", 3, 41, 1, 8, at(1_800), at(1_810)],
        ["s", 3, 42, 1, 8, at(3_800), 0],
      ],
    };
    const stalledAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: 520,
      heldDragDeferrals: 14,
      coalescedFrames: 14,
      framesInFlight: 1,
      submissionLimit: 1,
      admission: 1,
      oldestSerial: 42,
      lastPresentationTimelineAtMs: 9_980,
    });
    const stalledReport = await collectSplashStepFrameFailureReport(
      fakePage(stalledAfter, [stalledOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: stalledAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(stalledReport.state, "gpu-completion-stalled");
    assert.equal(stalledReport.pointerEvent.received, true);
    assert.equal(stalledReport.lastDeferralReason, "held-drag-submission-limit");
    assert.deepEqual(stalledReport.unfinishedGpuSubmissions, {
      pendingSubmissions: 1,
      oldestAgeMs: 6_200,
      oldestSerial: 42,
      oldestDevice: 3,
      unfinishedBeforeTimeline: 0,
      sinceLastCompletionMs: 8_190,
      stalled: true,
    });
    assert.equal(stalledReport.counters.atFailure.heldDragSubmissionDeferrals, 14);
    assert.equal(stalledReport.counters.atFailure.coalescedFrames, 14);

    // Pointer move arrived, and a younger held-drag submission deferred the frame without stalling.
    const deferredOwner = {
      gpuOwner: true,
      answeredAt: at(10_000),
      ownerWait: {},
      gpuObjects: { pendingSubmissions: 1 },
      gpuTimeline: [
        ["s", 3, 41, 1, 8, at(9_500), at(9_550)],
        ["s", 3, 42, 1, 8, at(9_600), 0],
      ],
    };
    const deferredReport = await collectSplashStepFrameFailureReport(
      fakePage(stalledAfter, [deferredOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: stalledAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(deferredReport.state, "gpu-submission-deferred");
    assert.equal(deferredReport.unfinishedGpuSubmissions.oldestAgeMs, 400);

    // Pointer move arrived, but the presentation timeline stopped advancing too.
    const pausedAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: 265,
      lastPresentationTimelineAtMs: 1_900,
    });
    const pausedReport = await collectSplashStepFrameFailureReport(
      fakePage(pausedAfter, [idleOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: pausedAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(pausedReport.state, "frame-loop-not-ticking");

    // Pointer move arrived and frames resumed after the wait timed out.
    const resumedAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      renderedFrames: 215,
      callbacks: 523,
      lastPresentationTimelineAtMs: 9_980,
    });
    const resumedReport = await collectSplashStepFrameFailureReport(
      fakePage(resumedAfter, [idleOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: before }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(resumedReport.state, "frames-resumed-after-timeout");

    // Page stopped answering, while the GPU owner worker still reported its unfinished submission.
    const hungReport = await collectSplashStepFrameFailureReport(
      fakePage(null, [stalledOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0 }],
        sinceWaitStart: () => 8_020,
        stepMs: 20,
      },
    );
    assert.equal(hungReport.state, "page-unresponsive");
    assert.equal(hungReport.afterFailure, null);
    assert.equal(hungReport.lastDeferralReason, "unavailable");
    assert.equal(hungReport.counters.atFailure, null);
    assert.equal(hungReport.unfinishedGpuSubmissions.pendingSubmissions, 1);
    assert.equal(hungReport.unfinishedGpuSubmissions.oldestAgeMs, 6_200);
  },
);

test(
  "collectSplashStepFrameFailureReport classifies idle ticks, stopped loops and worker timeouts",
  async () => {
    const before = dragProgressForTest();
    const fakePage = (afterProgress, workerAnswers) => ({
      evaluate: () =>
        afterProgress === null ? new Promise(() => {}) : Promise.resolve(afterProgress),
      workers: () =>
        workerAnswers.map((answer) => ({
          evaluate: () => (answer === null ? new Promise(() => {}) : Promise.resolve(answer)),
        })),
    });
    const idleOwner = {
      gpuOwner: true,
      answeredAt: at(10_000),
      ownerWait: {},
      gpuObjects: { pendingSubmissions: 0 },
      gpuTimeline: [["s", 3, 42, 1, 8, at(1_890), at(1_898)]],
    };

    // Pointer move arrived while the idle path kept pushing presentation timeline samples, even
    // though `callbacks` stays unchanged until the next rendered frame flushes it.
    const idleTickingAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: 265,
      lastPresentationTimelineAtMs: 9_980,
    });
    const idleTickingReport = await collectSplashStepFrameFailureReport(
      fakePage(idleTickingAfter, [idleOwner]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: idleTickingAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(idleTickingReport.state, "pointer-received-no-frame");

    // Without an idle-updated timeline sample, unchanged `callbacks` must not claim the loop
    // stopped ticking.
    const noTimelineBefore = dragProgressForTest({ lastPresentationTimelineAtMs: null });
    const noTimelineAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: 265,
      lastPresentationTimelineAtMs: null,
    });
    const noTimelineReport = await collectSplashStepFrameFailureReport(
      fakePage(noTimelineAfter, [idleOwner]),
      {
        step: 3,
        before: noTimelineBefore,
        reads: [{ sentMs: 0, answeredMs: 4, progress: noTimelineAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(noTimelineReport.state, "pointer-received-no-frame");

    // When the idle-updated timeline timestamp stays flat, the frame loop stopped ticking even if
    // `callbacks` is absent.
    const stoppedBefore = dragProgressForTest({
      callbacks: null,
      lastPresentationTimelineAtMs: 1_900,
    });
    const stoppedAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: null,
      lastPresentationTimelineAtMs: 1_900,
    });
    const stoppedReport = await collectSplashStepFrameFailureReport(
      fakePage(stoppedAfter, [idleOwner]),
      {
        step: 3,
        before: stoppedBefore,
        reads: [{ sentMs: 0, answeredMs: 4, progress: stoppedAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 50,
      },
    );
    assert.equal(stoppedReport.state, "frame-loop-not-ticking");

    // When the GPU owner worker times out while the page still reports a frame in flight under
    // Busy admission, classify as GPU deferral rather than a stopped loop.
    const deferredInFlightAfter = dragProgressForTest({
      pageMs: 10_000,
      pointerMoves: 3,
      lastPointerMoveAtMs: 2_100,
      callbacks: 265,
      framesInFlight: 1,
      submissionLimit: 1,
      admission: 1,
      oldestSerial: 42,
      lastPresentationTimelineAtMs: 1_900,
    });
    const workerTimeoutReport = await collectSplashStepFrameFailureReport(
      fakePage(deferredInFlightAfter, [null]),
      {
        step: 3,
        before,
        reads: [{ sentMs: 0, answeredMs: 4, progress: deferredInFlightAfter }],
        sinceWaitStart: () => 8_012,
        stepMs: 20,
      },
    );
    assert.equal(workerTimeoutReport.state, "gpu-submission-deferred");
    assert.equal(workerTimeoutReport.unfinishedGpuSubmissions.pendingSubmissions, null);
    assert.equal(workerTimeoutReport.lastDeferralReason, "held-drag-submission-limit");
  },
);
