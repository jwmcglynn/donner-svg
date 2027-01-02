import type { Page } from "@playwright/test";
import { boundBrowserDiagnostic } from "./browser-runtime-diagnostics";
import {
  type GpuProgress,
  gpuProgressOf,
  readWorkerGpuState,
  type UnfinishedSubmission,
  workersOnPageClock,
} from "./failure-canvas-evidence";
import { scaledMs } from "./test-timing";

// Evidence and diagnosis helpers of browser-presentation-regression.spec.ts that take their page
// as a parameter. They live here so that presentation-evidence_tests.mjs can drive them with fake
// pages and fixed records under Node, with no browser.

export interface SurfaceFrameSnapshot {
  renderedFrames: number;
  hostFrames: number | null;
  acquiredFrames: number | null;
  presentedFrames: number | null;
  lastAcquired: boolean | null;
  lastPresented: boolean | null;
}

export interface ScoredCanvasProbe {
  beforeRead: SurfaceFrameSnapshot;
  afterRead: SurfaceFrameSnapshot;
  opaquePixels: number | null;
  pngBase64: string | null;
}

function snapshotsAgree(left: SurfaceFrameSnapshot, right: SurfaceFrameSnapshot): boolean {
  return left.renderedFrames === right.renderedFrames && left.hostFrames === right.hostFrames
    && left.acquiredFrames === right.acquiredFrames
    && left.presentedFrames === right.presentedFrames
    && left.lastAcquired === right.lastAcquired
    && left.lastPresented === right.lastPresented;
}

export function scoredFrameIsStable(
  beforeScreenshot: SurfaceFrameSnapshot | null,
  canvasProbe: ScoredCanvasProbe | null,
): boolean {
  if (
    beforeScreenshot === null || canvasProbe === null || beforeScreenshot.hostFrames === null
    || beforeScreenshot.acquiredFrames === null || beforeScreenshot.presentedFrames === null
    || beforeScreenshot.lastAcquired === null || beforeScreenshot.lastPresented === null
  ) {
    return false;
  }
  return beforeScreenshot.hostFrames === beforeScreenshot.renderedFrames
    && snapshotsAgree(beforeScreenshot, canvasProbe.beforeRead)
    && snapshotsAgree(canvasProbe.beforeRead, canvasProbe.afterRead);
}

// A hung Gecko evaluation cannot replace the already-attached scored PNG or its assertion.
// The abandoned evaluation is never followed by another page command in this failure path.
// The geometry frame account also bounds its reads with this, and there the capture follows:
// an abandoned evaluation keeps running in the browser, so the bound covers a read that throws
// or is slow, not a browser that has stopped answering page commands.
export async function boundFailureDiagnostic<T>(
  work: Promise<T>,
  timeoutMs = scaledMs(2_000),
): Promise<T | null> {
  return boundBrowserDiagnostic(work, timeoutMs);
}

// Sample the canvas element after the scored screenshot failed, then once more
// after requesting another frame. These observers run at different times:
// a colored direct read beside a black screenshot records a disagreement in
// this window, and a zero after wake may precede the browser's next composite.
// Neither sample alone identifies which GPU or capture stage lost content.
//
// This diagnostic runs only after the original pixel assertion has failed;
// the wake cannot turn that failure into a pass.
export interface PresentedCanvasDiagnosis {
  beforeWake: number;
  afterWake: number;
  framesBeforeWake: number;
  framesAfterWake: number;
  hostBeforeWake: HostPresentationCounters | null;
  hostAfterWake: HostPresentationCounters | null;
  canvasWidth: number;
  canvasHeight: number;
}

export interface HostPresentationCounters {
  frames: number;
  acquiredFrames: number;
  presentedFrames: number;
  lastAcquired: boolean;
  lastPresented: boolean;
  underlaySequence: number;
  underlayHostFrame: number;
  checkerboardDraws: number;
  overviewTileDraws: number;
  activeTileDraws: number;
  underlayDirectMs: number;
  imguiVertices: number;
  imguiIndices: number;
  imguiCommandLists: number;
}

export async function diagnosePostFailureGpuReadback(
  page: Page,
  baselineFailed: boolean,
): Promise<object | null> {
  if (!baselineFailed) return null;
  const diagnosis = await boundFailureDiagnostic(
    (async () => {
      const before = await page.evaluate(() => ({
        hostFrameAtRequest: window.__donnerHostFrameTiming?.frames ?? null,
        renderedFramesAtRequest: window.__donnerMainLoopRenderedFrames || 0,
        request: window.__donnerRequestWgpuReadback?.() ?? 0,
      }));
      if (before.request <= 0) {
        return { unavailable: "WGPU readback request hook unavailable", ...before };
      }
      let completion = "completed";
      try {
        await page.waitForFunction(
          (requestId) => Number(window.__donnerWgpuReadbackCompleted || 0) >= requestId,
          before.request,
          { timeout: scaledMs(4_000) },
        );
      } catch {
        completion = "request did not complete";
      }
      const after = await page.evaluate(() => ({
        hostFrameAtRead: window.__donnerHostFrameTiming?.frames ?? null,
        renderedFramesAtRead: window.__donnerMainLoopRenderedFrames || 0,
        underlaySequenceAtRead: window.__donnerHostFrameTiming?.lastUnderlaySequence ?? null,
        stats: window.__donnerWgpuReadbackStats ?? null,
        starts: window.__donnerWgpuReadbackCaptureStarts || 0,
        completions: window.__donnerWgpuReadbackCaptureCompletions || 0,
        failures: window.__donnerWgpuReadbackCaptureFailures || 0,
        completedRequest: window.__donnerWgpuReadbackCompleted || 0,
      }));
      return {
        frameRelation: "later than the retained scored screenshot",
        ...before,
        completion,
        ...after,
      };
    })(),
    scaledMs(5_000),
  );
  return diagnosis ?? { unavailable: "post-failure WGPU readback unavailable" };
}

export async function diagnosePresentedCanvas(
  page: Page,
): Promise<PresentedCanvasDiagnosis | { unavailable: string }> {
  const diagnosis = await boundFailureDiagnostic(
    page.evaluate(async () => {
      const surface = document.getElementById("canvas") as HTMLCanvasElement | null;
      if (surface === null) {
        throw new Error("the editor canvas is missing");
      }
      const scratch = document.createElement("canvas");
      scratch.width = 240;
      scratch.height = 150;
      const context = scratch.getContext("2d", { willReadFrequently: true });
      if (context === null) {
        throw new Error("no 2d context for the canvas probe");
      }
      const hostCounters = (): HostPresentationCounters | null => {
        const host = window.__donnerHostFrameTiming;
        return host === undefined ? null : {
          frames: host.frames,
          acquiredFrames: host.surfaceAcquiredFrames,
          presentedFrames: host.surfacePresentedFrames,
          lastAcquired: host.lastSurfaceAcquired,
          lastPresented: host.lastSurfacePresented,
          underlaySequence: host.lastUnderlaySequence ?? 0,
          underlayHostFrame: host.lastUnderlayHostFrame ?? 0,
          checkerboardDraws: host.lastCheckerboardDraws ?? 0,
          overviewTileDraws: host.lastOverviewTileDraws ?? 0,
          activeTileDraws: host.lastActiveTileDraws ?? 0,
          underlayDirectMs: host.lastUnderlayDirectMs ?? 0,
          imguiVertices: host.lastImguiVertices ?? 0,
          imguiIndices: host.lastImguiIndices ?? 0,
          imguiCommandLists: host.lastImguiCommandLists ?? 0,
        };
      };
      // Count pixels that carry both coverage and hue, so the editor's own
      // chrome registers while the flat page background does not.
      const readColoredPixels = (): number => {
        context.clearRect(0, 0, scratch.width, scratch.height);
        context.drawImage(
          surface,
          0,
          0,
          surface.width,
          surface.height,
          0,
          0,
          scratch.width,
          scratch.height,
        );
        const pixels = context.getImageData(0, 0, scratch.width, scratch.height).data;
        let colored = 0;
        for (let index = 0; index < pixels.length; index += 4) {
          const red = pixels[index];
          const green = pixels[index + 1];
          const blue = pixels[index + 2];
          const alpha = pixels[index + 3];
          const spread = Math.max(red, green, blue) - Math.min(red, green, blue);
          if (alpha >= 40 && spread >= 12) {
            colored += 1;
          }
        }
        return colored;
      };

      const framesBeforeWake = window.__donnerMainLoopRenderedFrames || 0;
      const hostBeforeWake = hostCounters();
      const beforeWake = readColoredPixels();

      // Ask the editor for one frame through the same flag the page uses, then
      // wait for the loop to report it before reading again.
      window.__donnerEditorFrameRequested = true;
      const deadline = performance.now() + 2000;
      while (
        (window.__donnerMainLoopRenderedFrames || 0) === framesBeforeWake
        && performance.now() < deadline
      ) {
        await new Promise((resolve) => requestAnimationFrame(() => resolve(null)));
      }
      await new Promise((resolve) =>
        requestAnimationFrame(() => requestAnimationFrame(() => resolve(null)))
      );

      return {
        beforeWake,
        afterWake: readColoredPixels(),
        framesBeforeWake,
        framesAfterWake: window.__donnerMainLoopRenderedFrames || 0,
        hostBeforeWake,
        hostAfterWake: hostCounters(),
        canvasWidth: surface.width,
        canvasHeight: surface.height,
      };
    }),
    scaledMs(4_000),
  );
  return diagnosis ?? { unavailable: "canvas diagnosis unavailable" };
}

export async function diagnoseCanvasAfterState(
  page: Page,
  baselineFailed: boolean,
  stateAvailable: boolean,
): Promise<PresentedCanvasDiagnosis | { unavailable: string } | null> {
  if (!baselineFailed) return null;
  if (!stateAvailable) {
    return { unavailable: "canvas diagnosis skipped after state IPC unavailable" };
  }
  return diagnosePresentedCanvas(page);
}

// The application's own account of its canvas frames, read immediately before and after one
// capture. `uiVertices` is the UI vertex count the latest host frame recorded. `probe` is the
// canvas owner's surface frame probe; null when it is not installed or did not answer, which
// leaves the account incomplete. Its `frames` counts the owner's canvas acquisitions and
// `newestLateFrame` is the highest acquisition ordinal written after its acquiring task ended, on
// the same counter, so the two are equal when the newest acquired frame was written late.
export interface CanvasCaptureEvidence {
  surface: SurfaceFrameSnapshot;
  uiVertices: number | null;
  completedResults: number;
  presentedAtMs: number | null;
  probe: {
    canvasWorkers: number;
    frames: number;
    inTaskSubmits: number;
    lateSubmits: number;
    newestLateFrame: number | null;
  } | null;
}

// A probe that saw frames but none of their in-task writes cannot vouch for late writes either.
function frameAccountIsComplete(evidence: CanvasCaptureEvidence): boolean {
  return evidence.surface.acquiredFrames !== null && evidence.surface.presentedFrames !== null
    && evidence.probe?.canvasWorkers === 1 && evidence.probe.inTaskSubmits > 0;
}

// A late write never reaches the screen, so a newest frame written late leaves an empty or
// partial frame on screen even when it finished before the first read.
function newestCanvasFrameWasWrittenLate(evidence: CanvasCaptureEvidence): boolean {
  return evidence.probe !== null && evidence.probe.newestLateFrame === evidence.probe.frames;
}

// Why the editor, rather than the browser's capture, could explain an empty picture between the
// `before` and `after` reads, or null when its account is complete and shows only drawn frames.
// Every editor frame records the menu bar and panels, so a host frame with no UI vertices recorded
// no editor UI. This classifies evidence for a reader of a failed run; it decides nothing.
export function canvasCaptureImplicatesApplication(
  before: CanvasCaptureEvidence,
  after: CanvasCaptureEvidence,
): string | null {
  if (!frameAccountIsComplete(before) || !frameAccountIsComplete(after)) {
    return "the application's frame account is incomplete";
  }
  const acquired = after.surface.acquiredFrames! - before.surface.acquiredFrames!;
  const presented = after.surface.presentedFrames! - before.surface.presentedFrames!;
  if (acquired > presented) {
    return "a frame acquired the canvas without completing its draw";
  }
  if (before.surface.lastPresented !== true || after.surface.lastPresented !== true) {
    return "the latest host frame did not complete its presentation";
  }
  if ((before.uiVertices ?? 0) <= 0 || (after.uiVertices ?? 0) <= 0) {
    return "the latest host frame recorded no editor UI";
  }
  if (newestCanvasFrameWasWrittenLate(before) || newestCanvasFrameWasWrittenLate(after)) {
    return "the newest canvas frame was written after its acquiring task ended";
  }
  if (after.probe!.lateSubmits > before.probe!.lateSubmits) {
    return "a frame wrote to the canvas after its acquiring task ended";
  }
  return null;
}

// What the account records in place of a read that failed or outlasted its bound.
export interface UnavailableCanvasAccount {
  unavailable: string;
}

export const kUnavailableCanvasAccount: UnavailableCanvasAccount = {
  unavailable: "the frame account read failed or exceeded its bound",
};

export interface CanvasFrameAccountRecorder {
  read: () => Promise<CanvasCaptureEvidence>;
  attach: (json: string) => Promise<void>;
  boundMs: number;
}

async function readCanvasAccountOrUnavailable(
  recorder: CanvasFrameAccountRecorder,
): Promise<CanvasCaptureEvidence | UnavailableCanvasAccount> {
  const evidence = await boundFailureDiagnostic(
    Promise.resolve().then(recorder.read),
    recorder.boundMs,
  );
  return evidence ?? kUnavailableCanvasAccount;
}

function classifyCanvasAccount(
  before: CanvasCaptureEvidence | UnavailableCanvasAccount,
  after: CanvasCaptureEvidence | UnavailableCanvasAccount,
): string | null {
  if ("unavailable" in before || "unavailable" in after) {
    return "the application's frame account is unavailable";
  }
  return canvasCaptureImplicatesApplication(before, after);
}

// Take one capture between two reads of the editor's frame account and attach the account. Every
// read and the attach are bounded and caught, so the account can only be recorded as unavailable;
// the capture itself runs outside them and fails or returns exactly as it would without them.
export async function captureWithCanvasAccount(
  recorder: CanvasFrameAccountRecorder,
  capture: () => Promise<Buffer>,
): Promise<Buffer> {
  const before = await readCanvasAccountOrUnavailable(recorder);
  const png = await capture();
  const after = await readCanvasAccountOrUnavailable(recorder);
  const applicationImplication = classifyCanvasAccount(before, after);
  const json = JSON.stringify({ before, after, applicationImplication }, null, 2);
  await boundFailureDiagnostic(
    Promise.resolve().then(() => recorder.attach(json)),
    recorder.boundMs,
  );
  return png;
}

// The presentation queue, viewport and host frame fields a zoom completion is judged by; the
// browser publishes them as __donnerPresentationQueueStats, __donnerViewportStats and
// __donnerHostFrameTiming.
export type CompletedZoomState = {
  queue?: {
    captureId: number;
    inputRepresented: boolean;
    deviceLost?: boolean;
    viewportZoom: number;
  };
  viewport?: { zoom: number };
  host?: { lastSurfacePresented: boolean };
};

export function completedFrameMatchesCamera(state: CompletedZoomState): boolean {
  if (!state.queue || !state.viewport || !state.host?.lastSurfacePresented) return false;
  // Canvas-size commits change scene revision while retained tiles still cover the new camera.
  return state.queue.captureId > 0 && state.queue.deviceLost !== true
    && Math.abs(state.queue.viewportZoom - state.viewport.zoom) < 0.001;
}

export interface DragFrameAdmissionStats {
  scheduledAttempts: number;
  eventAttempts: number;
  scheduledIdle: number;
  eventIdle: number;
  scheduledRendered: number;
  eventRendered: number;
  blockedByFrame: number;
  blockedByGpu: number;
  eventDeferrals: number;
}

export interface TimelineDeferralEntry {
  atMs: number;
  admission: number;
  framesInFlight: number;
  oldestSerial: number;
}

export interface DragProgress {
  pageTimeOrigin: number;
  pageMs: number;
  pointerMoves: number | null;
  lastPointerMoveAtMs: number | null;
  renderedFrames: number;
  callbacks: number | null;
  lastFrameAtMs: number | null;
  heldDragDeferrals: number | null;
  coalescedFrames: number | null;
  framesInFlight: number | null;
  submissionLimit: number | null;
  admission: number | null;
  deviceLost: boolean | null;
  timeoutSerial: number | null;
  timeoutAgeMs: number | null;
  oldestSerial: number | null;
  submittedSerial: number | null;
  deviceCompletedSerial: number | null;
  lastPresentationTimelineAtMs: number | null;
  lastNonReadyTimelineAdmission: TimelineDeferralEntry | null;
  frameAdmission: DragFrameAdmissionStats | null;
}

export interface SplashStepFrameRead {
  sentMs: number;
  answeredMs?: number;
  progress?: DragProgress;
}

export interface PointerEventSummary {
  received: boolean | null;
  countBefore: number | null;
  countAtFailure: number | null;
  lastAtMsBefore: number | null;
  lastAtMsAtFailure: number | null;
}

export interface UnfinishedGpuSubmissionsSummary {
  pendingSubmissions: number | null;
  oldestAgeMs: number | null;
  oldestSerial: number | null;
  oldestDevice: number | null;
  unfinishedBeforeTimeline: number | null;
  sinceLastCompletionMs: number | null;
  stalled: boolean | null;
}

export interface DragStepCounters {
  renderedFrames: number;
  callbacks: number | null;
  heldDragSubmissionDeferrals: number | null;
  coalescedFrames: number | null;
}

export interface SplashStepFrameFailureReport {
  step: number;
  state: string;
  pointerEvent: PointerEventSummary;
  lastDeferralReason: string;
  unfinishedGpuSubmissions: UnfinishedGpuSubmissionsSummary;
  counters: {
    before: DragStepCounters;
    atFailure: DragStepCounters | null;
  };
  before: DragProgress;
  firstRead: SplashStepFrameRead | undefined;
  readCount: number;
  lastReads: SplashStepFrameRead[];
  afterFailure: DragProgress | null;
  afterFailureMs: number;
  gpuProgress: GpuProgress[];
}

/**
 * Read the page's existing pointer-delivery, frame-loop and presentation-queue state together.
 *
 * `renderedFrames` also counts a frame that the editor held back until an earlier GPU submission
 * completes; such a frame adds one to `coalescedFrames`, and to `heldDragDeferrals` in a drag.
 */
export function readDragProgress(page: Pick<Page, "evaluate">): Promise<DragProgress> {
  return page.evaluate(() => {
    const w = window as unknown as Record<string, unknown>;
    const obj = (key: string): Record<string, unknown> => {
      const value = w[key];
      return typeof value === "object" && value !== null ? value as Record<string, unknown> : {};
    };
    const num = (source: Record<string, unknown>, key: string): number | null => {
      const value = source[key];
      return typeof value === "number" ? value : null;
    };
    const findLastTimelineAtMs = (entries: unknown): number | null => {
      if (!Array.isArray(entries) || entries.length === 0) return null;
      const last = entries[entries.length - 1];
      return Array.isArray(last) && typeof last[0] === "number" ? last[0] : null;
    };
    const findLastNonReady = (entries: unknown): TimelineDeferralEntry | null => {
      if (!Array.isArray(entries)) return null;
      for (let index = entries.length - 1; index >= 0; --index) {
        const entry = entries[index];
        if (Array.isArray(entry) && typeof entry[1] === "number" && entry[1] !== 0) {
          return {
            atMs: entry[0],
            admission: entry[1],
            framesInFlight: entry[2],
            oldestSerial: entry[5],
          };
        }
      }
      return null;
    };
    const moves = obj("__donnerPointerMoves");
    const loop = obj("__donnerFrameLoopStats");
    const queue = obj("__donnerPresentationQueueStats");
    const admissionStats = w.__donnerFrameAdmissionStats as DragFrameAdmissionStats | undefined;
    return {
      pageTimeOrigin: performance.timeOrigin,
      pageMs: performance.now(),
      pointerMoves: num(moves, "count"),
      lastPointerMoveAtMs: num(moves, "lastAtMs"),
      renderedFrames: Number(w.__donnerMainLoopRenderedFrames || 0),
      callbacks: num(loop, "callbacks"),
      lastFrameAtMs: num(loop, "lastFrameAtMs"),
      heldDragDeferrals: num(queue, "heldDragSubmissionDeferrals"),
      coalescedFrames: num(queue, "coalescedFrames"),
      framesInFlight: num(queue, "framesInFlight"),
      submissionLimit: num(queue, "submissionLimit"),
      admission: num(queue, "admission"),
      deviceLost: typeof queue.deviceLost === "boolean" ? queue.deviceLost : null,
      timeoutSerial: num(queue, "timeoutSerial"),
      timeoutAgeMs: num(queue, "timeoutAgeMs"),
      oldestSerial: num(queue, "oldestSerial"),
      submittedSerial: num(queue, "submittedSerial"),
      deviceCompletedSerial: num(queue, "deviceCompletedSerial"),
      lastPresentationTimelineAtMs: findLastTimelineAtMs(w.__donnerPresentationTimeline),
      lastNonReadyTimelineAdmission: findLastNonReady(w.__donnerPresentationTimeline),
      frameAdmission: admissionStats ?? null,
    };
  });
}

function counterGrew(before: number | null, after: number | null): boolean {
  return before !== null && after !== null && after > before;
}

function admissionDeferralReason(
  admission: number | null,
  heldDragLimit: boolean,
  prior: boolean,
): string | null {
  const prefix = prior ? "prior-" : "";
  if (admission === 2) return `${prefix}submission-timed-out`;
  if (admission === 1) {
    return heldDragLimit ? `${prefix}held-drag-submission-limit` : `${prefix}submission-limit`;
  }
  return null;
}

function frameAdmissionDeferralReason(
  before: DragFrameAdmissionStats | null,
  after: DragFrameAdmissionStats | null,
): string | null {
  if (before === null || after === null) return null;
  if (after.blockedByFrame > before.blockedByFrame) return "frame-callback-blocked-by-frame";
  if (after.blockedByGpu > before.blockedByGpu) return "frame-callback-blocked-by-gpu";
  if (after.eventDeferrals > before.eventDeferrals) return "event-frame-deferred";
  return null;
}

function priorDeferralReason(after: DragProgress): string {
  const heldDragEver = (after.heldDragDeferrals ?? 0) > 0;
  const timelineReason = admissionDeferralReason(
    after.lastNonReadyTimelineAdmission?.admission ?? null,
    heldDragEver,
    true,
  );
  if (timelineReason !== null) return timelineReason;
  if (heldDragEver) return "prior-held-drag-submission-limit";
  if ((after.coalescedFrames ?? 0) > 0) return "prior-submission-limit";
  return "none";
}

/** Classify why presentation or frame admission was last deferred, from published counters. */
export function lastDeferralReason(before: DragProgress, after: DragProgress | null): string {
  if (after === null) return "unavailable";
  if (after.deviceLost === true) return "device-lost";
  const heldDragGrew = counterGrew(before.heldDragDeferrals, after.heldDragDeferrals);
  const currentAdmission = admissionDeferralReason(
    after.admission,
    after.submissionLimit === 1 || heldDragGrew,
    false,
  );
  if (currentAdmission !== null) return currentAdmission;
  const callbackReason = frameAdmissionDeferralReason(before.frameAdmission, after.frameAdmission);
  if (callbackReason !== null) return callbackReason;
  if (heldDragGrew) return "held-drag-submission-limit";
  if (counterGrew(before.coalescedFrames, after.coalescedFrames)) return "submission-limit";
  return priorDeferralReason(after);
}

function addOptionalCount(total: number | null, value: number | null): number | null {
  if (value === null) return total;
  return (total ?? 0) + value;
}

function pickOlderSubmission(
  current: UnfinishedSubmission | null,
  candidate: UnfinishedSubmission | null,
): UnfinishedSubmission | null {
  if (candidate === null) return current;
  return current === null || candidate.ageMs > current.ageMs ? candidate : current;
}

function minOptionalMs(current: number | null, candidate: number | null): number | null {
  if (candidate === null) return current;
  return current === null || candidate < current ? candidate : current;
}

function mergeStalled(current: boolean | null, candidate: boolean | null): boolean | null {
  if (candidate === null) return current;
  return current === true || candidate;
}

/** Summarize unfinished GPU submissions and the oldest submission age across reporting workers. */
export function summarizeUnfinishedGpuSubmissions(
  progress: GpuProgress[],
): UnfinishedGpuSubmissionsSummary {
  let pendingSubmissions: number | null = null;
  let unfinishedBeforeTimeline: number | null = null;
  let oldest: UnfinishedSubmission | null = null;
  let sinceLastCompletionMs: number | null = null;
  let stalled: boolean | null = null;
  for (const entry of progress) {
    pendingSubmissions = addOptionalCount(pendingSubmissions, entry.pendingSubmissions);
    unfinishedBeforeTimeline = addOptionalCount(
      unfinishedBeforeTimeline,
      entry.unfinishedBeforeTimeline,
    );
    oldest = pickOlderSubmission(oldest, entry.oldestUnfinishedSubmission);
    sinceLastCompletionMs = minOptionalMs(sinceLastCompletionMs, entry.sinceLastCompletionMs);
    stalled = mergeStalled(stalled, entry.stalled);
  }
  return {
    pendingSubmissions,
    oldestAgeMs: oldest?.ageMs ?? null,
    oldestSerial: oldest?.serial ?? null,
    oldestDevice: oldest?.device ?? null,
    unfinishedBeforeTimeline,
    sinceLastCompletionMs,
    stalled,
  };
}

function pointerEventSummary(
  before: DragProgress,
  after: DragProgress | null,
): PointerEventSummary {
  const countBefore = before.pointerMoves;
  const countAtFailure = after?.pointerMoves ?? null;
  const received = countBefore !== null && countAtFailure !== null
    ? countAtFailure > countBefore
    : null;
  return {
    received,
    countBefore,
    countAtFailure,
    lastAtMsBefore: before.lastPointerMoveAtMs,
    lastAtMsAtFailure: after?.lastPointerMoveAtMs ?? null,
  };
}

function dragStepCountersOf(progress: DragProgress): DragStepCounters {
  return {
    renderedFrames: progress.renderedFrames,
    callbacks: progress.callbacks,
    heldDragSubmissionDeferrals: progress.heldDragDeferrals,
    coalescedFrames: progress.coalescedFrames,
  };
}

function classifyGpuOrLoopState(
  before: DragProgress,
  afterFailure: DragProgress,
  pointerEvent: PointerEventSummary,
  gpu: UnfinishedGpuSubmissionsSummary,
): string {
  if (afterFailure.deviceLost === true) return "gpu-device-lost";
  if (gpu.stalled === true || afterFailure.admission === 2) return "gpu-completion-stalled";
  const pendingSubmissions = gpu.pendingSubmissions ?? afterFailure.framesInFlight ?? 0;
  const deferredByGpu = pendingSubmissions > 0
    && (afterFailure.admission === 1
      || counterGrew(before.coalescedFrames, afterFailure.coalescedFrames));
  if (deferredByGpu) return "gpu-submission-deferred";
  if (
    before.lastPresentationTimelineAtMs !== null
    && afterFailure.lastPresentationTimelineAtMs !== null
    && afterFailure.lastPresentationTimelineAtMs <= before.lastPresentationTimelineAtMs
  ) {
    return "frame-loop-not-ticking";
  }
  return pointerEvent.received === true ? "pointer-received-no-frame" : "unknown";
}

function classifyDragFrameMissingState(
  before: DragProgress,
  afterFailure: DragProgress | null,
  reads: SplashStepFrameRead[],
  pointerEvent: PointerEventSummary,
  gpu: UnfinishedGpuSubmissionsSummary,
): string {
  const lastRead = reads.at(-1);
  if (afterFailure === null || (lastRead !== undefined && lastRead.answeredMs === undefined)) {
    return "page-unresponsive";
  }
  if (pointerEvent.received === false) return "pointer-move-not-received";
  if (afterFailure.renderedFrames > before.renderedFrames) return "frames-resumed-after-timeout";
  return classifyGpuOrLoopState(before, afterFailure, pointerEvent, gpu);
}

/** Build the structured failure diagnosis for a drag step whose frame counter did not advance. */
export function diagnoseSplashStepFrameMissing(input: {
  step: number;
  before: DragProgress;
  reads: SplashStepFrameRead[];
  afterFailure: DragProgress | null;
  afterFailureMs: number;
  gpuProgress: GpuProgress[];
}): SplashStepFrameFailureReport {
  const pointerEvent = pointerEventSummary(input.before, input.afterFailure);
  const unfinishedGpuSubmissions = summarizeUnfinishedGpuSubmissions(input.gpuProgress);
  return {
    step: input.step,
    state: classifyDragFrameMissingState(
      input.before,
      input.afterFailure,
      input.reads,
      pointerEvent,
      unfinishedGpuSubmissions,
    ),
    pointerEvent,
    lastDeferralReason: lastDeferralReason(input.before, input.afterFailure),
    unfinishedGpuSubmissions,
    counters: {
      before: dragStepCountersOf(input.before),
      atFailure: input.afterFailure === null ? null : dragStepCountersOf(input.afterFailure),
    },
    before: input.before,
    firstRead: input.reads[0],
    readCount: input.reads.length,
    lastReads: input.reads.slice(-8),
    afterFailure: input.afterFailure,
    afterFailureMs: input.afterFailureMs,
    gpuProgress: input.gpuProgress,
  };
}

/** Read page and worker GPU state after a drag-frame wait times out, bounded by `stepMs`. */
export async function collectSplashStepFrameFailureReport(
  page: Pick<Page, "evaluate" | "workers">,
  options: {
    step: number;
    before: DragProgress;
    reads: SplashStepFrameRead[];
    sinceWaitStart?: () => number;
    stepMs?: number;
  },
): Promise<SplashStepFrameFailureReport> {
  const stepMs = options.stepMs ?? scaledMs(2_000);
  const workersPromise = readWorkerGpuState(page, stepMs);
  const afterFailure = await boundFailureDiagnostic(readDragProgress(page), stepMs);
  const workers = await workersPromise;
  const pageTimeOrigin = afterFailure?.pageTimeOrigin ?? options.before.pageTimeOrigin;
  const alignedWorkers = Number.isFinite(pageTimeOrigin)
    ? workersOnPageClock(workers, pageTimeOrigin)
    : workers;
  const gpuProgress = gpuProgressOf(alignedWorkers, afterFailure?.deviceLost === true);
  return diagnoseSplashStepFrameMissing({
    step: options.step,
    before: options.before,
    reads: options.reads,
    afterFailure,
    afterFailureMs: options.sinceWaitStart ? options.sinceWaitStart() : 0,
    gpuProgress,
  });
}

/** Format the key diagnosis fields into one line for the thrown assertion error. */
export function formatSplashStepFrameFailureSummary(
  report: SplashStepFrameFailureReport,
): string {
  return `drag-frame-diagnosis: state=${report.state} `
    + `pointerEvent=${JSON.stringify(report.pointerEvent)} `
    + `lastDeferralReason=${report.lastDeferralReason} `
    + `unfinishedGpuSubmissions=${JSON.stringify(report.unfinishedGpuSubmissions)} `
    + `counters=${JSON.stringify(report.counters)}`;
}
