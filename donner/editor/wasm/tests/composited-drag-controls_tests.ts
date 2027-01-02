import { expect, type Page, type TestInfo } from "@playwright/test";
import { readFileSync } from "node:fs";
import path from "node:path";
import { describe, test } from "node:test";
import { capturePinchEndpoint } from "./composited-pinch-measurement.mjs";
import {
  attachCompositedReadbacks,
  type CompositedSample,
  dragRegressions,
  type DrawnDragPosition,
  installCompositedPixelClassifier,
  installCompositedProbe,
  installFrameNumberReader,
  kFrameNumberRect,
  panMotionStats,
  startCompositedProbe,
  stopCompositedProbe,
} from "./composited-probe";
import {
  confirmBlueBodyRegressions,
  judgeReadbacks,
  kOldOrderingCssPerSample,
  kOrderingDrag,
  orderingTrajectoryRegion,
} from "./drag-ordering";
import { panStream } from "./gesture-streams";

test("pinch endpoint pixels wait for the matching completed presentation", async (t) => {
  async function capture(
    state: {
      viewportZoom: number;
      captureId: number;
      completedSerial: number;
      presentedZoom: number;
    },
    expectedZoom: number,
    priorCompletedSerial: number,
    capturedState = state,
  ): Promise<{ result: Awaited<ReturnType<typeof capturePinchEndpoint>>; pixelReads: number }> {
    let pixelReads = 0;
    const result = await capturePinchEndpoint({
      priorCompletedSerial,
      expectedZoom,
      readState: async () => state,
      readPixels: async () => {
        ++pixelReads;
        return { width: 136, ...capturedState };
      },
    });
    return { result, pixelReads };
  }

  await t.test("accepts an exact zoom-in completion", async () => {
    const measured = await capture(
      { viewportZoom: 1.25, captureId: 4, completedSerial: 11, presentedZoom: 1.25 },
      1.25,
      10,
    );
    expect(measured.result).toEqual({
      width: 136,
      captureId: 4,
      completedSerial: 11,
      presentedZoom: 1.25,
      viewportZoom: 1.25,
    });
    expect(measured.pixelReads).toBe(1);
  });

  await t.test("accepts an exact zoom-out completion", async () => {
    const measured = await capture(
      { viewportZoom: 0.8, captureId: 5, completedSerial: 21, presentedZoom: 0.8 },
      0.8,
      20,
    );
    expect(measured.result?.width).toBe(136);
    expect(measured.pixelReads).toBe(1);
  });

  await t.test("does not read pixels from a stale completed frame", async () => {
    const measured = await capture(
      { viewportZoom: 1.25, captureId: 4, completedSerial: 11, presentedZoom: 1.0 },
      1.25,
      10,
    );
    expect(measured.result).toBeNull();
    expect(measured.pixelReads).toBe(0);
  });

  await t.test("does not read pixels when no later completion exists", async () => {
    const measured = await capture(
      { viewportZoom: 1.25, captureId: 4, completedSerial: 10, presentedZoom: 1.25 },
      1.25,
      10,
    );
    expect(measured.result).toBeNull();
    expect(measured.pixelReads).toBe(0);
  });

  await t.test("rejects pixels captured from a different completion", async () => {
    const state = {
      viewportZoom: 1.25,
      captureId: 4,
      completedSerial: 11,
      presentedZoom: 1.25,
    };
    const measured = await capture(state, 1.25, 10, { ...state, completedSerial: 12 });
    expect(measured.result).toBeNull();
    expect(measured.pixelReads).toBe(1);
  });
});

// Pure-function coverage for the regression classifier itself. No page, no
// browser state: these pin the measurement physics that test (g) stands on,
// after two CI flakes showed the classifier reading something other than a
// presented position. The first counted pipeline latency at a drag REVERSAL as
// an out-of-order frame (presented content finishing the old direction for one
// sample after the pointer turned around). The second counted a change in the
// matching pixel POPULATION as a change in position: the editor's selection
// position chip covers part of the dragged rectangle, so the frames that draw
// it are missing those pixels and the centroid moves while the rectangle does
// not.
describe("dragRegressions classifier", () => {
  /** Side of the synthetic shape these fixtures present, read-back px. */
  const kSyntheticExtentPx = 24;

  /**
   * Sample with only the fields the classifier reads.
   *
   * The masked population is a rigid square centred on the centroid, because
   * that is what a dragged shape is: its extent travels with it. Fixtures that
   * need the centroid and the extent to DISAGREE - a shape with editor chrome
   * over part of it - build their samples with `partlyHiddenSample`.
   */
  function sampleAt(t: number, centroidX: number): CompositedSample {
    return {
      t,
      drawOk: true,
      coloredCentroidX: centroidX,
      coloredCentroidY: 50,
      coloredPixels: kSyntheticExtentPx * kSyntheticExtentPx,
      coloredMinX: centroidX - (kSyntheticExtentPx - 1) / 2,
      coloredMinY: 50 - (kSyntheticExtentPx - 1) / 2,
      coloredWidth: kSyntheticExtentPx,
      coloredHeight: kSyntheticExtentPx,
    } as unknown as CompositedSample;
  }

  function classifiedCentroid(
    yellowXs: readonly number[],
    cyanXs: readonly number[],
    colorMask: "yellow-content" | null,
  ): number {
    const previousWindow = Object.getOwnPropertyDescriptor(globalThis, "window");
    const classifierWindow: {
      __donnerMatchesCompositedContentPixel?: (
        red: number,
        green: number,
        blue: number,
        alpha: number,
      ) => boolean;
    } = {};
    Object.defineProperty(globalThis, "window", { configurable: true, value: classifierWindow });
    try {
      installCompositedPixelClassifier({
        minColorAlpha: 64,
        minColorSpread: 60,
        colorMask,
      });
      const matches = classifierWindow.__donnerMatchesCompositedContentPixel!;
      const matched = [
        ...yellowXs.filter(() => matches(240, 190, 10, 255)),
        ...cyanXs.filter(() => matches(10, 190, 220, 255)),
      ];
      return matched.reduce((sum, x) => sum + x, 0) / matched.length;
    } finally {
      if (previousWindow) Object.defineProperty(globalThis, "window", previousWindow);
      else Reflect.deleteProperty(globalThis, "window");
    }
  }

  test("yellow content motion excludes the legacy cyan-overlay false pop-back", () => {
    const backgroundYellow = 9;
    const legacySamples = [
      sampleAt(0, classifiedCentroid([1, 2, 3, backgroundYellow], [10, 11, 12, 13], null)),
      sampleAt(30, classifiedCentroid([1, 2, 3, backgroundYellow], [], null)),
      sampleAt(60, classifiedCentroid([3, 4, 5, backgroundYellow], [], null)),
    ];
    const pointer = [[0, 100, 200], [30, 103, 200], [60, 106, 200], [90, 109, 200]] as const;
    expect(dragRegressions(legacySamples, pointer, 1.0, 2.0, 150).map((item) => item.sampleIndex))
      .toEqual([1]);

    const maskedSamples = [
      sampleAt(
        0,
        classifiedCentroid([1, 2, 3, backgroundYellow], [10, 11, 12, 13], "yellow-content"),
      ),
      sampleAt(30, classifiedCentroid([1, 2, 3, backgroundYellow], [], "yellow-content")),
      sampleAt(60, classifiedCentroid([3, 4, 5, backgroundYellow], [], "yellow-content")),
    ];
    expect(dragRegressions(maskedSamples, pointer, 1.0, 2.0, 150)).toEqual([]);

    maskedSamples.push(
      sampleAt(90, classifiedCentroid([1, 2, 3, backgroundYellow], [], "yellow-content")),
    );
    expect(dragRegressions(maskedSamples, pointer, 1.0, 2.0, 150).map((item) => item.sampleIndex))
      .toEqual([3]);
  });

  test("ordering ROI covers every reversal at the prior spatial resolution", () => {
    const initial = { x: 400, y: 300, width: 180, height: 120 };
    const region = orderingTrajectoryRegion(initial);
    expect(region.width / region.sampleWidth).toBeLessThanOrEqual(kOldOrderingCssPerSample.x);
    expect(region.height / region.sampleHeight).toBeLessThanOrEqual(kOldOrderingCssPerSample.y);
    for (let step = 0; step <= 4096; ++step) {
      const fraction = step / 4096;
      const swing = Math.sin(fraction * Math.PI * kOrderingDrag.reversals);
      const dx = kOrderingDrag.dx * fraction + kOrderingDrag.reversalAmplitudePx * swing;
      const dy = kOrderingDrag.dy * fraction + kOrderingDrag.reversalAmplitudePx * 0.5 * swing;
      expect(initial.x + dx).toBeGreaterThanOrEqual(region.x);
      expect(initial.y + dy).toBeGreaterThanOrEqual(region.y);
      expect(initial.x + initial.width + dx).toBeLessThanOrEqual(region.x + region.width);
      expect(initial.y + initial.height + dy).toBeLessThanOrEqual(region.y + region.height);
    }
    // At the guaranteed resolution, a real 5 CSS px backstep remains larger than the unchanged
    // one-readback-pixel ordering threshold.
    expect(5 / (region.width / region.sampleWidth)).toBeGreaterThan(1);
  });

  /** Pointer trace moving +3 css px per 10 ms until `reverseAt`, then -3. */
  function reversingTrace(
    endMs: number,
    reverseAt: number,
  ): Array<readonly [number, number, number]> {
    const trace: Array<readonly [number, number, number]> = [];
    let x = 100;
    for (let t = 0; t <= endMs; t += 10) {
      trace.push([t, x, 200] as const);
      x += t < reverseAt ? 3 : -3;
    }
    return trace;
  }

  test("a pop-back during steady one-direction motion is reported", () => {
    const trace = reversingTrace(600, Infinity);
    // Presented follows the pointer with a 60 ms lag, except sample index 6
    // re-presents a position from 5 samples earlier: a genuine older frame.
    const samples: CompositedSample[] = [];
    for (let i = 0; i < 18; ++i) {
      const t = 60 + i * 30;
      const lagged = 100 + ((t - 60) / 10) * 3;
      samples.push(sampleAt(t, i === 6 ? lagged - 45 : lagged));
    }
    const violations = dragRegressions(samples, trace);
    expect(violations.map((v) => v.sampleIndex)).toEqual([6]);
    // A real older frame carries the whole shape back, so the reported extent
    // travels with the centroid rather than staying put.
    expect(violations.map((v) => ({ presentedDx: v.presentedDx, extentDx: v.extentDx })))
      .toEqual([{ presentedDx: -36, extentDx: -36 }]);
  });

  test("evidence names the prior usable sample across an unreadable frame", () => {
    const samples = [
      sampleAt(0, 100),
      { ...sampleAt(30, 105), drawOk: false },
      sampleAt(60, 80),
    ];
    const violations = dragRegressions(samples, [[0, 100, 200], [60, 120, 200]]);
    expect(violations.map((violation) => [violation.predecessorIndex, violation.sampleIndex]))
      .toEqual([[0, 2]]);
  });

  test("one sample of lag at a pointer reversal is latency, not a violation", () => {
    // The CI flake's shape: pointer reverses at t=300; the presented centroid
    // lags 60 ms, so for two samples after the reversal it still moves in the
    // old direction while the pointer moves in the new one.
    const trace = reversingTrace(600, 300);
    const samples: CompositedSample[] = [];
    for (let i = 0; i < 18; ++i) {
      const t = 60 + i * 30;
      const laggedT = t - 60;
      const lagged = laggedT < 300
        ? 100 + (laggedT / 10) * 3
        : 100 + 90 - ((laggedT - 300) / 10) * 3;
      samples.push(sampleAt(t, lagged));
    }
    expect(dragRegressions(samples, trace)).toEqual([]);
  });

  test("a slow pipeline's lag at a reversal is excused only within the latency window", () => {
    // The CI shape: presentation lags the pointer by ~300 ms on a loaded
    // runner, so after the t=600 reversal the content keeps moving the old
    // way for several samples. A 150 ms latency window cannot reach back to
    // motion that explains it and reports a violation; the CI-scaled window
    // the specs pass covers it. Both classifications are pinned.
    const trace = reversingTrace(1200, 600);
    const samples: CompositedSample[] = [];
    for (let i = 0; i < 36; ++i) {
      const t = 300 + i * 30;
      const laggedT = t - 300;
      const lagged = laggedT < 600
        ? 100 + (laggedT / 10) * 3
        : 100 + 180 - ((laggedT - 600) / 10) * 3;
      samples.push(sampleAt(t, lagged));
    }
    expect(dragRegressions(samples, trace, 1.0, 2.0, 600).length).toBe(0);
    expect(dragRegressions(samples, trace, 1.0, 2.0, 150).length).toBeGreaterThan(0);
  });

  test("the apex-cancellation shape from CI is excused: slow pointer at a turn, content finishing the old way", () => {
    // Reconstruction of the observed CI false positives: the sample interval
    // sits well past the t=600 apex (pointer now firmly leftward), while the
    // presented content still moves right with a ~350 ms lag. A formulation
    // that reads one net-displacement window anchored before the interval
    // straddles the apex, cancels below the noise floor, and reports latency
    // as a violation. The lag sweep finds the pre-apex rightward window that
    // explains the motion.
    const trace = reversingTrace(1200, 600);
    const samples: CompositedSample[] = [];
    for (let i = 0; i < 30; ++i) {
      const t = 350 + i * 30;
      const laggedT = t - 350;
      const lagged = laggedT < 600
        ? 100 + (laggedT / 10) * 3
        : 100 + 180 - ((laggedT - 600) / 10) * 3;
      samples.push(sampleAt(t, lagged));
    }
    expect(dragRegressions(samples, trace, 1.0, 2.0, 600)).toEqual([]);
  });

  test("a stale frame that no latency in the window explains is still reported", () => {
    // Reversal at t=300, pop-back at t=930: every lag hypothesis up to 600 ms
    // lands in the post-reversal leftward phase, so a presented step back
    // toward an already-left position matches no plausible latency and must
    // be reported even though a reversal exists earlier in the drag.
    const trace = reversingTrace(1200, 300);
    const samples: CompositedSample[] = [];
    for (let i = 0; i < 30; ++i) {
      const t = 60 + i * 30;
      const laggedT = t - 60;
      const lagged = laggedT < 300
        ? 100 + (laggedT / 10) * 3
        : 100 + 90 - ((laggedT - 300) / 10) * 3;
      samples.push(sampleAt(t, Math.max(lagged, 40)));
    }
    // Sample 29 (t=930) re-presents a position 20 px to the RIGHT of the
    // lagged trajectory: a position the leftward drag left 200+ ms ago under
    // every lag hypothesis.
    samples[29] = sampleAt(samples[29].t, samples[29].coloredCentroidX + 20);
    const violations = dragRegressions(samples, trace, 1.0, 2.0, 600);
    expect(violations.map((v) => v.sampleIndex)).toEqual([29]);
  });

  /**
   * A consecutive frame pair retained from a red run of this lane on CI.
   *
   * Everything here is measured, not modelled: `trace` is the recorded pointer
   * stream around the pair, and the centroids and the bounding box come from
   * the two read-back images the run attached. In every pair the later frame's
   * masked pixels are a strict SUBSET of the earlier frame's and the two
   * bounding boxes are identical - the shape did not move at all. What changed
   * is the editor's own chrome: the selection position chip clamps to the
   * artboard's top-left corner once a drag carries the selection off the
   * artboard, so it lands on the dragged rectangle, and the frames where it is
   * drawn are missing exactly the pixels it covers. Reading that as a position
   * is what reported an older frame in a document that never moved.
   */
  interface MeasuredFrame {
    t: number;
    centroidX: number;
    centroidY: number;
    pixels: number;
  }

  interface PartlyHiddenFramePair {
    name: string;
    trace: Array<readonly [number, number, number]>;
    boundingBox: { minX: number; minY: number; width: number; height: number };
    earlier: MeasuredFrame;
    later: MeasuredFrame;
  }

  function partlyHiddenSample(
    boundingBox: PartlyHiddenFramePair["boundingBox"],
    frame: MeasuredFrame,
  ): CompositedSample {
    return {
      t: frame.t,
      drawOk: true,
      coloredPixels: frame.pixels,
      coloredCentroidX: frame.centroidX,
      coloredCentroidY: frame.centroidY,
      coloredMinX: boundingBox.minX,
      coloredMinY: boundingBox.minY,
      coloredWidth: boundingBox.width,
      coloredHeight: boundingBox.height,
    } as unknown as CompositedSample;
  }

  const kPartlyHiddenFramePairs: PartlyHiddenFramePair[] = [
    {
      name: "chip drawn over the rectangle's top-left corner",
      trace: [
        [36602.42, 297.875567, 298.438351],
        [36654.60, 297.118639, 297.331977],
        [36699.98, 295.322267, 296.217313],
        [36736.82, 293.205649, 296.346521],
        [36766.36, 292.199876, 294.818285],
        [36807.70, 291.217578, 294.247043],
        [36835.56, 289.108474, 294.050686],
        [36883.86, 287.256958, 292.390915],
      ],
      boundingBox: { minX: 43, minY: 22, width: 25, height: 34 },
      earlier: { t: 36864.36, centroidX: 54.944444, centroidY: 38.425532, pixels: 846 },
      later: { t: 36883.96, centroidX: 55.533069, centroidY: 40.083333, pixels: 756 },
    },
    {
      name: "chip drawn while the rectangle still spans the artboard corner",
      trace: [
        [27330.56, 304.530555, 300.995808],
        [27389.02, 303.733552, 300.494740],
        [27422.30, 301.822677, 300.408923],
        [27467.40, 300.167322, 298.850920],
        [27513.08, 299.584132, 298.857245],
        [27561.64, 298.493788, 298.269401],
        [27599.26, 296.487127, 296.927561],
      ],
      boundingBox: { minX: 40, minY: 20, width: 31, height: 38 },
      earlier: { t: 27562.00, centroidX: 54.926621, centroidY: 38.408703, pixels: 1172 },
      later: { t: 27599.46, centroidX: 55.772595, centroidY: 40.414966, pixels: 1029 },
    },
    {
      name: "chip drawn later in the same drag, one sample apart",
      trace: [
        [43508.84, 293.205649, 296.346521],
        [43540.54, 292.199876, 294.818285],
        [43571.54, 291.217578, 294.247043],
        [43634.66, 289.108474, 294.050686],
        [43673.98, 287.256958, 292.390915],
        [43713.02, 286.457179, 292.299920],
        [43744.12, 285.120714, 291.575901],
        [43783.36, 282.863346, 290.121135],
      ],
      boundingBox: { minX: 42, minY: 21, width: 25, height: 34 },
      earlier: { t: 43744.42, centroidX: 53.972813, centroidY: 37.462175, pixels: 846 },
      later: { t: 43783.50, centroidX: 54.595628, centroidY: 39.435792, pixels: 732 },
    },
  ];

  test("editor chrome hiding part of the shape is not an older frame", () => {
    const verdicts = Object.fromEntries(kPartlyHiddenFramePairs.map((pair) => [
      pair.name,
      dragRegressions(
        [
          partlyHiddenSample(pair.boundingBox, pair.earlier),
          partlyHiddenSample(pair.boundingBox, pair.later),
        ],
        pair.trace,
        1.0,
        2.0,
        150,
      ),
    ]));
    expect(
      verdicts,
      "each pair's two frames share one bounding box, so the shape held its position"
        + " and the centroid shift is the hidden pixels, not a presented position",
    ).toEqual(Object.fromEntries(kPartlyHiddenFramePairs.map((pair) => [pair.name, []])));
  });

  test("a position chip entering the blue top edge is not an older frame", () => {
    // Measured from the retained Firefox CI frame pair. The chip first covered the top-left
    // blue pixels between samples, while the unoccluded filled body did not move backwards.
    const trace = Array.from(
      { length: 32 },
      (_, index) => [index * 10, 100 - index * 0.25, 200 - index * 0.25] as const,
    );
    const before = {
      ...sampleAt(200, 62.8753488372093),
      coloredCentroidY: 43.54,
      coloredPixels: 2150,
      coloredMinX: 40,
      coloredMinY: 21,
      coloredWidth: 47,
      coloredHeight: 46,
    };
    const after = {
      ...sampleAt(260, 63.26093514328809),
      coloredCentroidY: 45.52187028657617,
      coloredPixels: 1989,
      coloredMinX: 40,
      coloredMinY: 22,
      coloredWidth: 46,
      coloredHeight: 46,
    };
    const candidates = dragRegressions([before, after], trace, 1.0, 2.0, 150);
    expect(candidates.map((candidate) => candidate.sampleIndex)).toEqual([1]);
    const beforeBody = {
      ...before,
      coloredPixels: 1641,
      coloredCentroidX: 62.945,
      coloredCentroidY: 66,
      coloredMinY: 21,
      coloredWidth: 47,
    };
    const afterBody = {
      ...after,
      coloredPixels: 1649,
      coloredCentroidX: 62.407,
      coloredCentroidY: 67,
      coloredMinY: 22,
      coloredWidth: 46,
    };
    expect(confirmBlueBodyRegressions(candidates, [[beforeBody, afterBody]], trace, 150))
      .toEqual([]);

    // A rigid stale frame moves the unoccluded filled body as well. It must still fail at the
    // same one-pixel ordering tolerance even when the chip is present in another part of a frame.
    const stale = {
      ...after,
      coloredCentroidX: before.coloredCentroidX + 4,
      coloredCentroidY: before.coloredCentroidY + 4,
      coloredMinX: before.coloredMinX + 4,
      coloredMinY: before.coloredMinY + 4,
      coloredWidth: before.coloredWidth,
    };
    const staleBody = {
      ...beforeBody,
      t: after.t,
      coloredCentroidX: beforeBody.coloredCentroidX + 4,
      coloredCentroidY: beforeBody.coloredCentroidY + 4,
      coloredMinX: beforeBody.coloredMinX + 4,
      coloredMinY: beforeBody.coloredMinY + 4,
    };
    const staleCandidates = dragRegressions([before, stale], trace, 1.0, 2.0, 150);
    expect(
      confirmBlueBodyRegressions(staleCandidates, [[beforeBody, staleBody]], trace, 150)
        .map((candidate) => candidate.sampleIndex),
    ).toEqual([1]);
  });

  test("a shape that really moved back is still reported", () => {
    // The same centroid shift as the pairs above, with the bounding box carried
    // back by it and rounded the way the probe reports one: that is a shape at
    // an earlier position, and the extent evidence must not excuse it.
    const pair = kPartlyHiddenFramePairs[0];
    const shiftX = pair.later.centroidX - pair.earlier.centroidX;
    const shiftY = pair.later.centroidY - pair.earlier.centroidY;
    const samples = [
      partlyHiddenSample(pair.boundingBox, pair.earlier),
      partlyHiddenSample({
        ...pair.boundingBox,
        minX: Math.round(pair.boundingBox.minX + shiftX),
        minY: Math.round(pair.boundingBox.minY + shiftY),
      }, pair.later),
    ];
    const violations = dragRegressions(samples, pair.trace, 1.0, 2.0, 150);
    expect(violations.map((v) => ({
      sampleIndex: v.sampleIndex,
      extentDx: v.extentDx,
      extentDy: v.extentDy,
    }))).toEqual([{ sampleIndex: 1, extentDx: 1, extentDy: 2 }]);
  });

  test("the quantised box keeps its verdict once a pop-back projects past 1.4 px", () => {
    // The box is reported in whole read-back pixels, so rounding each edge can
    // move its projection by up to half a pixel per axis and a pop-back barely
    // past the 1.0 tolerance can round to no movement at all. Sweeping a rigid
    // 25x34 shape over 625 sub-pixel phases and every direction in 3 degree
    // steps puts that loss entirely below a projection of 1.4 read-back px,
    // which is under every pair above. This pins the floor so a later change to
    // the box or the tolerance cannot quietly raise it.
    const pair = kPartlyHiddenFramePairs[0];
    const pointerDx = pair.trace[pair.trace.length - 1][1]
      - pair.trace[pair.trace.length - 2][1];
    const pointerDy = pair.trace[pair.trace.length - 1][2]
      - pair.trace[pair.trace.length - 2][2];
    const pointerLength = Math.hypot(pointerDx, pointerDy);
    const missedProjections: number[] = [];
    for (let magnitude = 1.0; magnitude <= 6.0; magnitude += 0.1) {
      for (let degrees = 0; degrees < 360; degrees += 3) {
        const radians = (degrees * Math.PI) / 180;
        const dx = Math.cos(radians) * magnitude;
        const dy = Math.sin(radians) * magnitude;
        const projection = (dx * pointerDx + dy * pointerDy) / pointerLength;
        if (projection >= -1.4) continue;
        for (let phase = 0; phase < 625; ++phase) {
          // The shape sits at a sub-pixel offset the read-back cannot see; only
          // its rounded box reaches the classifier, on both sides of the pair.
          const offsetX = (phase % 25) / 25;
          const offsetY = Math.floor(phase / 25) / 25;
          const before = {
            ...pair.boundingBox,
            minX: Math.round(pair.boundingBox.minX + offsetX),
            minY: Math.round(pair.boundingBox.minY + offsetY),
          };
          const after = {
            ...pair.boundingBox,
            minX: Math.round(pair.boundingBox.minX + offsetX + dx),
            minY: Math.round(pair.boundingBox.minY + offsetY + dy),
          };
          const moved = dragRegressions(
            [
              partlyHiddenSample(before, pair.earlier),
              partlyHiddenSample(after, {
                ...pair.later,
                centroidX: pair.earlier.centroidX + dx,
                centroidY: pair.earlier.centroidY + dy,
              }),
            ],
            pair.trace,
            1.0,
            2.0,
            150,
          );
          if (moved.length === 0) missedProjections.push(projection);
        }
      }
    }
    expect(
      missedProjections.slice(0, 5),
      `${missedProjections.length} rigid pop-backs projecting past 1.4 read-back px`
        + " were excused by the extent evidence; the quantised box lost a verdict the"
        + " centroid tolerance had already accepted",
    ).toEqual([]);
  });
});

describe("frame numbers in the picture", () => {
  const kWidth = 126;
  const kHeight = 94;
  // The cells as case g reads them: 128 by 36 CSS px at its read-back scale, between pixels.
  const kCells = { x: 85.1, y: 1.6, width: 38.7, height: 13.95 };

  /** Read-back pixels with the cells that the editor draws for `frame`. */
  function pictureWith(frame: number): Uint8ClampedArray {
    const pixels = new Uint8ClampedArray(kWidth * kHeight * 4);
    for (let y = 0; y < kHeight; ++y) {
      for (let x = 0; x < kWidth; ++x) {
        const column = Math.floor((x + 0.5 - kCells.x) / (kCells.width / 8));
        const row = Math.floor((y + 0.5 - kCells.y) / (kCells.height / 3));
        if (column < 0 || column >= 8 || row < 0 || row >= 3) continue;
        const cell = row * 8 + column;
        const bit = (frame >> (cell % 12)) % 2 === 1;
        const level = bit === (cell < 12) ? 255 : 0;
        pixels.set([level, level, level, 255], (y * kWidth + x) * 4);
      }
    }
    return pixels;
  }

  function read(pixels: Uint8ClampedArray): number | null {
    const previousWindow = Object.getOwnPropertyDescriptor(globalThis, "window");
    const page: Pick<Window, "__donnerReadFrameNumber"> = {};
    Object.defineProperty(globalThis, "window", { configurable: true, value: page });
    try {
      installFrameNumberReader();
      return page.__donnerReadFrameNumber!(pixels, kWidth, kCells);
    } finally {
      if (previousWindow) Object.defineProperty(globalThis, "window", previousWindow);
      else Reflect.deleteProperty(globalThis, "window");
    }
  }

  test("every number reads back", () => {
    const numbers = Array.from({ length: 4096 }, (_, frame) => frame);
    expect(numbers.filter((frame) => read(pictureWith(frame)) !== frame)).toEqual([]);
  });

  test("a covered, mixed or missing number is unreadable", () => {
    const verdicts: Record<string, number | null> = {
      missing: read(new Uint8ClampedArray(kWidth * kHeight * 4)),
    };
    // An opaque box from the corner of the cells, `width` by `height` read-back px.
    const covered = (level: number, width: number, height: number) => {
      const pixels = pictureWith(1234);
      for (let y = 1; y < 1 + height; ++y) {
        for (let x = 85; x < 85 + width; ++x) {
          pixels.set([level, level, level, 255], (y * kWidth + x) * 4);
        }
      }
      return read(pixels);
    };
    for (const level of [0, 128, 255]) verdicts[`covered with ${level}`] = covered(level, 12, 9);
    // Bit 0 of 1234 is not set, so its cell is black.
    verdicts["one black cell in gray"] = covered(128, 5, 5);
    const blended = pictureWith(1234);
    pictureWith(1229).forEach((value, index) => blended[index] = (blended[index] + value) / 2);
    verdicts.blended = read(blended);
    // The left half of one picture beside the right half of the other one.
    const torn = pictureWith(1234);
    const other = pictureWith(1229);
    for (let y = 0; y < kHeight; ++y) {
      const [from, to] = [(y * kWidth + 104) * 4, (y + 1) * kWidth * 4];
      torn.set(other.subarray(from, to), from);
    }
    verdicts.torn = read(torn);
    expect(verdicts).toEqual(
      Object.fromEntries(Object.keys(verdicts).map((name) => [name, null])),
    );
  });

  test("the number lies in the sampled region, clear of the shape's path", () => {
    // Basic Shapes draws the blue rectangle at (32, 32), 180 by 120, in artboard px.
    const blue = { x: 32, y: 32, width: 180, height: 120 };
    const region = orderingTrajectoryRegion(blue);
    const number = kFrameNumberRect;
    expect(number.x).toBeGreaterThan(region.x);
    expect(number.y).toBeGreaterThan(region.y);
    expect(number.x + number.width).toBeLessThan(region.x + region.width);
    const clearances = Array.from({ length: 4097 }, (_, step) => {
      const fraction = step / 4096;
      const swing = Math.sin(fraction * Math.PI * kOrderingDrag.reversals)
        * kOrderingDrag.reversalAmplitudePx;
      const right = blue.x + blue.width + kOrderingDrag.dx * fraction + swing;
      const top = blue.y + kOrderingDrag.dy * fraction + swing * 0.5;
      return Math.max(number.x - right, top - (number.y + number.height));
    });
    // The selection handles are 9 px wide, so they reach about 5 px past the shape.
    expect(Math.min(...clearances)).toBeGreaterThan(6);
  });
});

describe("old read-backs", () => {
  const kSampleCount = 140;
  const kDragMs = 1_800;
  const kPress = { x: 408, y: 353 };
  const kScale = { x: 0.302, y: 0.3875 };
  const kFirstFrame = 40;
  const kFrameMs = 16;

  /**
   * The drag of case g, with a sample of every editor frame. The frames from 10 to the end of the
   * drag, 126, follow the pointer 50 ms late; before and after them the shape rests and the editor
   * records no position.
   */
  function reversingDrag(sampleCount = kSampleCount, dragMs = kDragMs) {
    const dragEnd = Math.ceil((160 + dragMs + 50) / kFrameMs);
    const trace = Array.from({ length: 162 }, (_, i) => {
      const fraction = (i + 1) / 162;
      const swing = Math.sin(fraction * Math.PI * kOrderingDrag.reversals)
        * kOrderingDrag.reversalAmplitudePx;
      return [
        160 + fraction * dragMs,
        kPress.x + kOrderingDrag.dx * fraction + swing,
        kPress.y + kOrderingDrag.dy * fraction + swing * 0.5,
      ] as const;
    });
    const layers = Array.from({ length: sampleCount }, (_, i) => {
      const [, x, y] = trace.findLast(([t]) => t <= i * kFrameMs - 50) ?? [0, kPress.x, kPress.y];
      return { x: Math.round(x) - 378, y: Math.round(y) - 323 };
    });
    const samples = layers.map((layer, i) => {
      const right = Math.round(95.15 + layer.x * kScale.x);
      const bottom = Math.round(67.5 + layer.y * kScale.y);
      return {
        t: i * kFrameMs,
        drawOk: true,
        meanAlpha: 137,
        coloredPixels: 2484,
        coloredCentroidX: 68.15 + layer.x * kScale.x,
        coloredCentroidY: 44.5 + layer.y * kScale.y,
        coloredMinX: right - 54,
        coloredMinY: bottom - 46,
        coloredWidth: 54,
        coloredHeight: 46,
        pictureFrame: kFirstFrame + i,
        presentedFrame: { frameId: kFirstFrame + i },
      } as unknown as CompositedSample;
    });
    const drawnDragPositions: DrawnDragPosition[] = layers.map((layer, i) => ({
      frameId: kFirstFrame + i,
      presented: true,
      x: i < 10 || i > dragEnd ? null : layer.x,
      y: i < 10 || i > dragEnd ? null : layer.y,
      zoom: 1,
      completedAtMs: i * kFrameMs,
      admissionSequence: 900 + i,
    }));
    return {
      samples,
      drawnDragPositions: drawnDragPositions as DrawnDragPosition[] | null,
      press: kPress,
      trace,
      readbackScale: kScale,
    };
  }
  type Drag = ReturnType<typeof reversingDrag>;

  /**
   * Sample `index` returns the picture of sample `source`, with that picture's number. A negative
   * source is a frame from before the first sample, when the shape was at rest.
   */
  function readOld(drag: Drag, index: number, source: number): void {
    const { t, presentedFrame } = drag.samples[index];
    drag.samples[index] = { ...drag.samples[Math.max(0, source)], t, presentedFrame };
    if (source < 0) drag.samples[index].pictureFrame = kFirstFrame + source;
  }

  /** Sample `index` returns no pixels. */
  function readBlank(drag: Drag, index: number): void {
    Object.assign(drag.samples[index], {
      meanAlpha: 0,
      coloredPixels: 0,
      coloredCentroidX: -1,
      coloredCentroidY: -1,
      pictureFrame: null,
    });
  }

  /** Sample `index` shows a frame of which the GPU had only drawn the checkerboard. */
  function readUnfinished(drag: Drag, index: number): void {
    const { meanAlpha } = drag.samples[index];
    readBlank(drag, index);
    Object.assign(drag.samples[index], {
      meanAlpha,
      coloredMinX: -1,
      coloredMinY: -1,
      coloredWidth: 0,
      coloredHeight: 0,
    });
  }

  const violationsOf = (samples: readonly CompositedSample[], drag: Drag) =>
    dragRegressions(samples, drag.trace, 1.0, 2.0, 150).map(({ sampleIndex }) => sampleIndex);

  function judge(change: (drag: Drag) => void, drag = reversingDrag()) {
    change(drag);
    const { oldReadbacks, samples, problems } = judgeReadbacks(drag);
    return { oldReadbacks, problems, violations: violationsOf(samples, drag) };
  }
  const kClean = { oldReadbacks: [], problems: [], violations: [] };

  test("a drag in order has no problems", () => {
    expect(judge(() => {})).toEqual(kClean);
  });

  test("one old read-back of any age is excused at every position", () => {
    const drag = reversingDrag();
    const failures: string[] = [];
    // Where the position check would report the old picture: at it, or only at the next sample.
    const reported = { atSample: 0, atNext: 0 };
    for (const frames of [7, 16, 25, 40]) {
      for (let index = 1; index < kSampleCount - 1; ++index) {
        const changed = { ...drag, samples: [...drag.samples] };
        readOld(changed, index, index - frames);
        const raw = violationsOf(changed.samples, changed);
        if (raw.includes(index)) ++reported.atSample;
        else if (raw.includes(index + 1)) ++reported.atNext;
        const verdict = judgeReadbacks(changed);
        const [old] = verdict.oldReadbacks;
        if (
          verdict.oldReadbacks.length !== 1 || old.sampleIndex !== index
          || old.ageMs !== (index < frames ? null : frames * kFrameMs)
          || verdict.problems.length > 0
          || violationsOf(verdict.samples, changed).length > 0
        ) failures.push(`sample ${index}, ${frames} frames old`);
      }
    }
    expect(failures).toEqual([]);
    expect(reported.atSample).toBeGreaterThan(20);
    expect(reported.atNext).toBeGreaterThan(20);
  });

  test("a step back between the samples around an old read-back is still reported", () => {
    const { problems, violations } = judge((drag) => {
      readOld(drag, 41, 20);
      // Every later picture is of an earlier position, under a new number.
      for (let index = 42; index < 46; ++index) {
        const { pictureFrame } = drag.samples[index];
        readOld(drag, index, index - 12);
        drag.samples[index].pictureFrame = pictureFrame;
      }
    });
    expect(violations).toContain(42);
    expect(problems).toContain(
      "sample 42 does not show the shape where the editor drew it in frame 82",
    );
  });

  test("a blank read counts as an old one", () => {
    expect(judge((drag) => readBlank(drag, 30))).toEqual({
      ...kClean,
      oldReadbacks: [{ sampleIndex: 30, frame: null, newestFrame: 69, ageMs: null }],
    });
    expect(judge((drag) => drag.samples[30].drawOk = false).oldReadbacks).toMatchObject([
      { sampleIndex: 30, frame: null },
    ]);
  });

  test("an unfinished picture counts as a blank read, with the same limits", () => {
    const unfinishedAt = (...indices: number[]) =>
      judge((drag) => indices.forEach((index) => readUnfinished(drag, index)));
    expect(unfinishedAt(30)).toEqual({
      ...kClean,
      oldReadbacks: [{ sampleIndex: 30, frame: null, newestFrame: 69, ageMs: null }],
    });
    expect(judge((drag) => drag.samples[30].pictureFrame = null).oldReadbacks).toMatchObject([
      { sampleIndex: 30, frame: null },
    ]);
    expect(unfinishedAt(30, 36).problems).toEqual([]);
    expect(unfinishedAt(30, 35).problems).toEqual([
      expect.stringMatching(/sample 35 shows nothing only 4 current samples/),
    ]);
    expect(unfinishedAt(30, 50, 70).problems).toEqual([
      "3 old or blank read-backs; this drag can have at most 2",
    ]);
    expect(unfinishedAt(30, 31, 32, 33).problems).toEqual([
      "more than 3 blank reads end at sample 33",
    ]);
  });

  test("blank reads before the first picture are not judged", () => {
    expect(judge((drag) => [0, 1, 2].forEach((index) => readBlank(drag, index)))).toEqual(kClean);
  });

  test("up to three blank reads in a row are one event", () => {
    const blankRun = (length: number) =>
      judge((drag) => {
        for (let index = 30; index < 30 + length; ++index) readBlank(drag, index);
        readOld(drag, 80, 60);
      });
    expect(blankRun(3)).toMatchObject({ problems: [], violations: [] });
    expect(blankRun(3).oldReadbacks).toHaveLength(4);
    expect(blankRun(4).problems).toEqual(["more than 3 blank reads end at sample 33"]);
  });

  test("alternating old and current pictures fail from every start", () => {
    const passes: string[] = [];
    for (const count of [2, 3, 4]) {
      for (let start = 1; start + 2 * count < kSampleCount; ++start) {
        const { oldReadbacks, problems } = judge((drag) => {
          for (let i = 0; i < count; ++i) readOld(drag, start + 2 * i, start - 7);
        });
        expect(oldReadbacks).toHaveLength(count);
        if (!problems.some((problem) => problem.includes("only 1 current samples after"))) {
          passes.push(`${count} from sample ${start}`);
        }
      }
    }
    expect(passes).toEqual([]);
  });

  test("two old read-backs need five current samples between them", () => {
    const withGap = (current: number) =>
      judge((drag) => {
        readOld(drag, 40, 20);
        readOld(drag, 41 + current, 21);
      }).problems;
    expect(withGap(5)).toEqual([]);
    expect(withGap(4)).toEqual([expect.stringMatching(/sample 45 .* only 4 current samples/)]);
  });

  test("the number of old read-backs is limited by the length of the drag", () => {
    const readOldAt = (indices: number[], drag: Drag) =>
      judge((changed) => indices.forEach((index) => readOld(changed, index, index - 18)), drag);
    const spread = (count: number) => Array.from({ length: count }, (_, i) => 30 + i * 40);
    expect(readOldAt(spread(2), reversingDrag())).toMatchObject({ problems: [], violations: [] });
    expect(readOldAt(spread(3), reversingDrag()).problems).toEqual([
      "3 old or blank read-backs; this drag can have at most 2",
    ]);
    // The size of the drag that failed with two old read-backs, at the samples that it reported.
    const longDrag = () => reversingDrag(618, 7_200);
    expect(readOldAt([171, 401], longDrag())).toMatchObject({ problems: [], violations: [] });
    expect(readOldAt(spread(12), longDrag()).problems).toEqual([]);
    expect(readOldAt(spread(13), longDrag()).problems).toEqual([
      "13 old or blank read-backs; this drag can have at most 12",
    ]);
  });

  test("a canvas that stops showing completed frames fails", () => {
    for (const from of [10, 60]) {
      const { oldReadbacks, problems } = judge((drag) => {
        for (let index = from; index < kSampleCount; ++index) readOld(drag, index, from - 1);
      });
      expect(oldReadbacks).toEqual([]);
      expect(problems).toContain(
        `the last sample shows ${kFirstFrame + from - 1} instead of frame 174 or later`,
      );
    }
  });

  test("the summary has the numbers behind the limits", () => {
    const summary = (change: (drag: Drag) => void) => {
      const drag = reversingDrag();
      change(drag);
      return judgeReadbacks(drag).summary;
    };
    expect(summary(() => {})).toBe(
      "0 old or blank read-backs (limit 2) in 140 samples, smallest distance none,"
        + " shown frame at most 0 samples behind the completed one",
    );
    expect(summary((drag) => {
      readOld(drag, 30, 10);
      readOld(drag, 50, 20);
      readOld(drag, 57, 20);
      // The canvas shows the frame of three samples ago, once.
      for (const index of [80, 81, 82]) readOld(drag, index, 79);
    })).toBe(
      "3 old or blank read-backs (limit 2) in 140 samples, smallest distance 6 current samples,"
        + " shown frame at most 3 samples behind the completed one",
    );
  });

  test("the drag's first and last recorded positions can be away from its ends", () => {
    // The editor drew no frame of the first or last part of the path, so the shape rests at the
    // press until a frame shows it already displaced.
    for (const skipped of [1, 4, 8, 12]) {
      const late = judge((drag) => {
        for (let index = 10; index < 13 + skipped; ++index) {
          const { pictureFrame } = drag.samples[index];
          readOld(drag, index, 0);
          drag.samples[index].pictureFrame = pictureFrame;
          drag.drawnDragPositions![index].x = null;
        }
      });
      const early = judge((drag) => {
        for (let index = 126 - skipped; index <= 126; ++index) {
          const { pictureFrame } = drag.samples[index];
          readOld(drag, index, kSampleCount - 1);
          drag.samples[index].pictureFrame = pictureFrame;
          drag.drawnDragPositions![index].x = null;
        }
      });
      expect({ skipped, late, early }).toEqual({ skipped, late: kClean, early: kClean });
    }
  });

  test("frame numbers can pass 4096", () => {
    const wrap = (drag: Drag) => {
      drag.samples.forEach((sample, i) => {
        sample.pictureFrame = (4_030 + i) % 4_096;
        sample.presentedFrame!.frameId = 4_030 + i;
      });
      drag.drawnDragPositions!.forEach((position, i) => position.frameId = 4_030 + i);
    };
    expect(judge(wrap)).toEqual(kClean);
    expect(judge((drag) => {
      wrap(drag);
      readOld(drag, 70, 60);
    })).toMatchObject({ oldReadbacks: [{ frame: 4_090, newestFrame: 4_099 }], problems: [] });
  });

  const kFailingCases: Array<{
    name: string;
    change: (drag: Drag) => void;
    problems: RegExp[];
  }> = [
    {
      name: "the old picture stays for two samples",
      change: (drag) => {
        readOld(drag, 41, 20);
        readOld(drag, 42, 20);
      },
      problems: [/sample 42 shows frame 60 only 0 current samples after another/],
    },
    {
      name: "the second sample in a row is old, but newer than the first",
      change: (drag) => {
        readOld(drag, 41, 20);
        readOld(drag, 42, 21);
      },
      problems: [/sample 42 shows frame 61 only 0 current samples after another/],
    },
    {
      name: "a blank read follows an old one",
      change: (drag) => {
        readOld(drag, 41, 20);
        readBlank(drag, 42);
      },
      problems: [/sample 42 shows nothing only 0 current samples after another/],
    },
    {
      name: "the drag ends with an old picture",
      change: (drag) => readOld(drag, kSampleCount - 1, 100),
      problems: [/the last sample shows 140 instead of frame 178 or later/],
    },
    {
      name: "the drag ends with a blank read",
      change: (drag) => readBlank(drag, kSampleCount - 1),
      problems: [/the last sample shows nothing instead of frame 178 or later/],
    },
    {
      name: "the first picture does not show the shape",
      change: (drag) => {
        Object.assign(drag.samples[0], { coloredPixels: 0, coloredCentroidX: -1 });
        Object.assign(drag.samples[0], { coloredMinX: -1, coloredMinY: -1 });
        Object.assign(drag.samples[0], { coloredWidth: 0, coloredHeight: 0 });
      },
      problems: [/sample 0 does not show the shape where the editor drew it in frame 40/],
    },
    {
      name: "the first picture has no readable number",
      change: (drag) => readUnfinished(drag, 0),
      problems: [/sample 0, the first picture, has no readable frame number/],
    },
    {
      name: "the drag ends with an unfinished picture",
      change: (drag) => readUnfinished(drag, kSampleCount - 1),
      problems: [/the last sample shows nothing instead of frame 178 or later/],
    },
    {
      name: "a picture with a number does not show the shape",
      change: (drag) => {
        const { pictureFrame } = drag.samples[41];
        readUnfinished(drag, 41);
        drag.samples[41].pictureFrame = pictureFrame;
      },
      problems: [/sample 41 does not show the shape where the editor drew it in frame 81/],
    },
    {
      name: "one picture shows a new number and an old position",
      change: (drag) => {
        const { pictureFrame } = drag.samples[41];
        readOld(drag, 41, 20);
        drag.samples[41].pictureFrame = pictureFrame;
      },
      problems: [/sample 41 does not show the shape where the editor drew it in frame 81/],
    },
    {
      name: "a picture after the drag shows an old position",
      change: (drag) => {
        const { pictureFrame } = drag.samples[130];
        readOld(drag, 130, 100);
        drag.samples[130].pictureFrame = pictureFrame;
      },
      problems: [/sample 130 does not show the shape where the editor drew it in frame 170/],
    },
    {
      name: "the editor drew one sampled frame at an old position",
      change: (drag) => {
        const { pictureFrame } = drag.samples[41];
        readOld(drag, 41, 20);
        drag.samples[41].pictureFrame = pictureFrame;
        const { x, y } = drag.drawnDragPositions![20];
        Object.assign(drag.drawnDragPositions![41], { x, y });
      },
      problems: [/editor drew frame \d+ off the pointer's path or out of order/],
    },
    {
      name: "the editor drew one frame that no sample saw at an old position",
      change: (drag) => {
        drag.samples.splice(41, 1);
        const { x, y } = drag.drawnDragPositions![20];
        Object.assign(drag.drawnDragPositions![41], { x, y });
      },
      problems: [/editor drew frame \d+ off the pointer's path or out of order/],
    },
    {
      name: "the editor completed an older frame after a newer one",
      change: (drag) => {
        const positions = drag.drawnDragPositions!;
        [positions[41], positions[42]] = [positions[42], positions[41]];
        positions.forEach((position, i) => position.admissionSequence = 900 + i);
      },
      problems: [
        /editor completed frame 81 after a newer one/,
        /editor drew frame 81 off the pointer's path or out of order/,
      ],
    },
    {
      name: "a frame that no sample saw is missing from the record",
      change: (drag) => {
        drag.samples.splice(41, 1);
        drag.drawnDragPositions!.splice(41, 1);
      },
      problems: [/record misses frames before 82/],
    },
    {
      name: "the record ends before the last picture",
      change: (drag) => drag.drawnDragPositions!.pop(),
      problems: [/record has no frame 179, which sample 139 shows/],
    },
    {
      name: "the editor gives up a frame after it cleared the canvas",
      change: (drag) => {
        readUnfinished(drag, 41);
        drag.drawnDragPositions![41].presented = false;
      },
      problems: [/editor did not present all of frame 81/],
    },
    {
      name: "a frame inside the drag has no position",
      change: (drag) => {
        drag.samples.splice(41, 1);
        drag.drawnDragPositions![41].x = null;
      },
      problems: [/recorded no position for frame 81/],
    },
  ];
  for (const { name, change, problems } of kFailingCases) {
    test(`fails: ${name}`, () => {
      expect(judge(change).problems).toEqual(
        problems.map((problem) => expect.stringMatching(problem)),
      );
    });
  }

  test("fails: nothing was recorded or shown", () => {
    expect(judge((drag) => drag.drawnDragPositions = null).problems[0]).toMatch(
      /recorded no positions/,
    );
    expect(judge((drag) => drag.samples.forEach((_, index) => readBlank(drag, index))).problems)
      .toEqual(["no sample shows a picture"]);
  });

  test("the probe waits for the record of the last picture", async () => {
    const page: Record<string, unknown> = {
      __donnerCompositedProbe: {
        samples: [{ pictureFrame: 3 }, { pictureFrame: 4 }],
        stop() {},
      },
      __donnerDrawnDragPositions: [{ frameId: 4_096 + 3 }],
    };
    let frames = 0;
    const nextFrame = (callback: () => void) =>
      queueMicrotask(() => {
        if (++frames === 3) {
          (page.__donnerDrawnDragPositions as object[]).push({ frameId: 4_096 + 4 });
        }
        callback();
      });
    const previousWindow = Object.getOwnPropertyDescriptor(globalThis, "window");
    const previousFrame = Object.getOwnPropertyDescriptor(globalThis, "requestAnimationFrame");
    Object.defineProperty(globalThis, "window", { configurable: true, value: page });
    Object.defineProperty(globalThis, "requestAnimationFrame", {
      configurable: true,
      value: nextFrame,
    });
    try {
      const result = await stopCompositedProbe(
        { evaluate: (callback: () => unknown) => callback() } as unknown as Page,
        {
          outputPath: (file: string) => path.join(process.env.TEST_TMPDIR!, file),
          attach: async () => {},
        } as unknown as TestInfo,
        null,
      );
      expect(result.drawnDragPositions).toHaveLength(2);
      expect(frames, "the wait ends in the frame that records the picture").toBe(3);
    } finally {
      if (previousWindow) Object.defineProperty(globalThis, "window", previousWindow);
      else Reflect.deleteProperty(globalThis, "window");
      if (previousFrame) {
        Object.defineProperty(globalThis, "requestAnimationFrame", previousFrame);
      } else {
        Reflect.deleteProperty(globalThis, "requestAnimationFrame");
      }
    }
  });
});

test("composited readback capture keeps exact slots and bounds retained memory", async () => {
  const attached: string[] = [];
  const output = {
    outputPath: (file: string) => path.join(process.env.TEST_TMPDIR!, file),
    attach: async (name: string) => {
      attached.push(name);
    },
  };
  const pending: Array<() => void> = [];
  let drawable = true;
  let encodingAllowed = false;
  const encoded: Array<{ data: Uint8ClampedArray; width: number; height: number }> = [];
  const png = Buffer.from(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVQIHWP4z8DwHwAFgAI/ScLbtAAAAABJRU5ErkJggg==",
    "base64",
  );
  const pixels = new Uint8ClampedArray([255, 0, 0, 255]);
  const context = {
    clearRect() {},
    drawImage() {},
    getImageData: () => ({ data: pixels }),
    putImageData(image: { data: Uint8ClampedArray; width: number; height: number }) {
      expect(encodingAllowed).toBe(true);
      encoded.push({ ...image, data: image.data.slice() });
    },
  };
  const readback = {
    width: 1,
    height: 1,
    getContext: () => context,
    toDataURL() {
      if (!encodingAllowed) throw new Error("PNG encoding must wait until sampling stops");
      expect(encoded.length).toBeGreaterThan(0);
      return `data:image/png;base64,${png.toString("base64")}`;
    },
  };
  const surface = {
    width: 1,
    height: 1,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 1, height: 1 }),
  };
  const globals = {
    window: {},
    ImageData: class {
      data: Uint8ClampedArray;
      width: number;
      height: number;
      constructor(data: Uint8ClampedArray, width: number, height: number) {
        this.data = data;
        this.width = width;
        this.height = height;
      }
    },
    document: { createElement: () => readback, querySelector: () => drawable ? surface : null },
    requestAnimationFrame: (callback: () => void) => pending.push(callback),
  };
  const previous = new Map(
    Object.keys(globals).map((name) =>
      [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const
    ),
  );
  for (const [name, value] of Object.entries(globals)) {
    Object.defineProperty(globalThis, name, { configurable: true, value });
  }
  try {
    const fakePage = {
      evaluate: async (callback: (argument: unknown) => unknown, argument: unknown) =>
        callback(argument),
    };
    await installCompositedProbe(fakePage as unknown as Page, {
      sampleWidth: 1,
      sampleHeight: 1,
      captureReadbacks: true,
    });
    await startCompositedProbe(fakePage as unknown as Page);
    const probe = (globals.window as unknown as {
      __donnerCompositedProbe: {
        samples: CompositedSample[];
        rawReadbacks: Array<Uint8ClampedArray | null>;
        rawReadbackBytes: number;
        rawReadbackOverflow: boolean;
        stop(): void;
      };
    }).__donnerCompositedProbe;
    pending.shift()!();
    expect(probe.rawReadbacks).toEqual([new Uint8ClampedArray([255, 0, 0, 255])]);
    pixels[0] = 0;
    pixels[1] = 255;
    pending.shift()!();
    expect(probe.rawReadbacks).toEqual([
      new Uint8ClampedArray([255, 0, 0, 255]),
      new Uint8ClampedArray([0, 255, 0, 255]),
    ]);
    expect(probe.rawReadbackBytes).toBe(8);
    await expect(attachCompositedReadbacks(fakePage, output, [0])).rejects.toThrow(/Stop/);
    drawable = false;
    pending.shift()!();
    expect(probe.rawReadbacks[2]).toBeNull();
    expect(probe.rawReadbackOverflow).toBe(false);
    drawable = true;
    probe.rawReadbackBytes = 64 * 1024 * 1024 - 3;
    pending.shift()!();
    expect(probe.rawReadbacks[3]).toBeNull();
    expect(probe.rawReadbackBytes).toBe(64 * 1024 * 1024 - 3);
    expect(probe.rawReadbackOverflow).toBe(true);
    expect(probe.rawReadbacks.length).toBe(probe.samples.length);
    probe.stop();
    await expect(attachCompositedReadbacks(fakePage, output, [0])).rejects.toThrow(
      /memory budget/,
    );
    probe.rawReadbackOverflow = false;
    await expect(attachCompositedReadbacks(fakePage, output, [2])).rejects.toThrow(/Missing/);
    const retainedFirstFrame = probe.rawReadbacks[0];
    probe.rawReadbacks[0] = new Uint8ClampedArray([1, 2]);
    await expect(attachCompositedReadbacks(fakePage, output, [0])).rejects.toThrow(
      /dimensions/,
    );
    probe.rawReadbacks[0] = retainedFirstFrame;
    encodingAllowed = true;
    const evidence = await attachCompositedReadbacks(fakePage, output, [0, 1]);
    expect(attached).toEqual(["composited-frame-0", "composited-frame-1"]);
    expect(evidence.indices).toEqual([0, 1]);
    expect(evidence.bytes).toBe(png.length * 2);
    expect(encoded).toEqual([
      { data: new Uint8ClampedArray([255, 0, 0, 255]), width: 1, height: 1 },
      { data: new Uint8ClampedArray([0, 255, 0, 255]), width: 1, height: 1 },
    ]);
    for (const index of evidence.indices) {
      expect(readFileSync(output.outputPath(`composited-frame-${index}.png`))).toEqual(png);
    }
  } finally {
    for (const [name, descriptor] of previous) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor);
      else Reflect.deleteProperty(globalThis, name);
    }
  }
});

describe("panStream alternating legs", () => {
  async function runWithMockPage(
    options: {
      samplesPerLeg?: number;
      hasProbe?: boolean;
      momentumMs?: number;
      minProbeSamples?: number;
      maxLegs?: number;
      /** Time that the page loses while it handles the second wheel event. */
      stallMs?: number;
    },
  ): Promise<{
    result: Awaited<ReturnType<typeof panStream>>;
    wheelDeltas: number[];
    wheelTimes: number[];
  }> {
    const wheelDeltas: number[] = [];
    const wheelTimes: number[] = [];
    const probe = options.hasProbe === false ? undefined : { samples: [] as number[] };
    let nowMs = 0;
    let wheelCount = 0;
    const activeCount = 6;
    const target = {
      dispatchEvent(event: { type: string; deltaY?: number }) {
        if (event.type === "wheel") {
          wheelDeltas.push(event.deltaY ?? 0);
          wheelTimes.push(nowMs);
          wheelCount += 1;
          if (wheelCount === 2) nowMs += options.stallMs ?? 0;
          if (
            probe !== undefined
            && options.samplesPerLeg !== undefined
            && wheelCount % activeCount === 0
          ) {
            for (let index = 0; index < options.samplesPerLeg; ++index) {
              probe.samples.push(wheelCount);
            }
          }
        }
      },
    };
    const globals = {
      window: probe === undefined ? {} : { __donnerCompositedProbe: probe },
      document: { getElementById: (id: string) => (id === "canvas" ? target : null) },
      performance: { now: () => nowMs },
      setTimeout: (callback: () => void, ms: number) => {
        nowMs += Math.max(1, ms);
        callback();
        return 0;
      },
      PointerEvent: class {
        type: string;
        constructor(type: string) {
          this.type = type;
        }
      },
      WheelEvent: class {
        static DOM_DELTA_PIXEL = 0;
        type: string;
        deltaY: number;
        constructor(type: string, init: { deltaY?: number } = {}) {
          this.type = type;
          this.deltaY = init.deltaY ?? 0;
        }
      },
    };
    const previous = new Map(
      Object.keys(globals).map((name) =>
        [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const
      ),
    );
    for (const [name, value] of Object.entries(globals)) {
      Object.defineProperty(globalThis, name, { configurable: true, value });
    }
    try {
      const fakePage = {
        evaluate: async (callback: (argument: unknown) => unknown, argument: unknown) =>
          callback(argument),
      };
      const result = await panStream(fakePage as unknown as Page, { x: 100, y: 100 }, {
        dxPerSec: 0,
        dyPerSec: 420,
        durationMs: 100,
        hz: 60,
        momentumMs: options.momentumMs ?? 0,
        minProbeSamples: options.minProbeSamples,
        maxLegs: options.maxLegs,
      });
      return { result, wheelDeltas, wheelTimes };
    } finally {
      for (const [name, descriptor] of previous) {
        if (descriptor) Object.defineProperty(globalThis, name, descriptor);
        else Reflect.deleteProperty(globalThis, name);
      }
    }
  }

  test("stops after one leg when minProbeSamples is omitted", async () => {
    const { result, wheelDeltas } = await runWithMockPage({ momentumMs: 50 });
    expect(result.legs).toBe(1);
    expect(result.activeWheelEvents).toBe(6);
    expect(result.momentumWheelEvents).toBe(3);
    expect(wheelDeltas.length).toBe(9);
    expect(result.totalDeltaX).toBe(0);
    expect(result.totalDeltaY).toBeGreaterThan(42);
  });

  test("stops after one leg when the probe already reaches minProbeSamples", async () => {
    const { result, wheelDeltas } = await runWithMockPage({
      samplesPerLeg: 12,
      minProbeSamples: 12,
    });
    expect(result.legs).toBe(1);
    expect(result.activeWheelEvents).toBe(6);
    expect(wheelDeltas.every((delta) => delta === 7)).toBe(true);
    expect(result.totalDeltaY).toBeCloseTo(42, 6);
  });

  test("alternates legs until minProbeSamples is met", async () => {
    const { result, wheelDeltas } = await runWithMockPage({
      samplesPerLeg: 5,
      minProbeSamples: 12,
    });
    expect(result.legs).toBe(3);
    expect(result.activeWheelEvents).toBe(18);
    expect(wheelDeltas.slice(0, 6).every((delta) => delta === 7)).toBe(true);
    expect(wheelDeltas.slice(6, 12).every((delta) => delta === -7)).toBe(true);
    expect(wheelDeltas.slice(12, 18).every((delta) => delta === 7)).toBe(true);
    expect(result.totalDeltaX).toBe(0);
    expect(result.totalDeltaY).toBeCloseTo(42, 6);
  });

  test("keeps trailing momentum aligned with the final reversed leg", async () => {
    const { result, wheelDeltas } = await runWithMockPage({
      samplesPerLeg: 6,
      minProbeSamples: 12,
      momentumMs: 50,
    });
    expect(result.legs).toBe(2);
    expect(result.activeWheelEvents).toBe(12);
    expect(result.momentumWheelEvents).toBe(3);
    expect(wheelDeltas.slice(0, 6).every((delta) => delta === 7)).toBe(true);
    expect(wheelDeltas.slice(6, 12).every((delta) => delta === -7)).toBe(true);
    expect(wheelDeltas.slice(12).every((delta) => delta < 0)).toBe(true);
    expect(result.totalDeltaY).toBeLessThan(0);
  });

  test("stops at maxLegs if the probe stays short", async () => {
    const { result } = await runWithMockPage({
      samplesPerLeg: 2,
      minProbeSamples: 12,
      maxLegs: 3,
    });
    expect(result.legs).toBe(3);
    expect(result.activeWheelEvents).toBe(18);
  });

  for (const minProbeSamples of [undefined, 12]) {
    const mode = minProbeSamples === undefined ? "one leg" : "alternating legs";

    test(`keeps the requested rate after a page stall: ${mode}`, async () => {
      const { result, wheelTimes } = await runWithMockPage({
        samplesPerLeg: 6,
        minProbeSamples,
        stallMs: 1000,
      });
      const gaps = wheelTimes.slice(1).map((time, index) => time - wheelTimes[index]);
      expect(result.activeWheelEvents).toBe(minProbeSamples === undefined ? 6 : 12);
      expect(gaps[1]).toBeGreaterThan(1000);
      expect(Math.min(...gaps), `gaps between wheel events: ${gaps}`).toBeGreaterThan(16);
    });
  }

  test("returns to its schedule after a delay of about one interval", async () => {
    const { wheelTimes } = await runWithMockPage({ stallMs: 20 });
    expect(wheelTimes.length).toBe(6);
    expect(wheelTimes[5]).toBeCloseTo((5 * 1000) / 60, 6);
  });

  test("throws when minProbeSamples is requested without an installed probe", async () => {
    await expect(
      runWithMockPage({ hasProbe: false, minProbeSamples: 12 }),
    ).rejects.toThrow(/composited probe not installed/);
  });
});

describe("panMotionStats wheel-event metric", () => {
  function sample(
    wheelEvents: number | undefined,
    centroidY: number,
    options: { drawOk?: boolean; centroidX?: number } = {},
  ): CompositedSample {
    return {
      drawOk: options.drawOk ?? true,
      coloredCentroidX: options.centroidX ?? 48,
      coloredCentroidY: centroidY,
      wheelEvents,
    } as unknown as CompositedSample;
  }

  test("ignores whole-page stalls where no wheel events arrive", () => {
    const samples = [
      sample(0, 20),
      sample(2, 20),
      sample(2, 20),
      sample(2, 20),
      sample(2, 20),
      sample(3, 24),
      sample(5, 24),
      sample(6, 28),
    ];
    const stats = panMotionStats(samples);
    expect(stats).toEqual({
      usableSamples: 8,
      wheelCountSamples: 8,
      totalWheelEvents: 6,
      maxUnmovedWheelEvents: 2,
      maxWheelEventsBetweenMoves: 3,
      skippedReversalIntervals: 0,
    });
  });

  test("keeps sparse healthy frames below both limits", () => {
    const samples = [
      sample(0, 10),
      sample(14, 32),
      sample(27, 54),
      sample(41, 76),
    ];
    const stats = panMotionStats(samples);
    expect(stats.maxUnmovedWheelEvents).toBe(0);
    expect(stats.maxWheelEventsBetweenMoves).toBe(14);
    expect(stats.totalWheelEvents).toBe(41);
  });

  test("catches an epoch-pinned pan across all wheel events", () => {
    const samples = [
      sample(0, 48),
      sample(15, 48),
      sample(30, 48),
      sample(45, 48),
      sample(63, 48),
    ];
    const stats = panMotionStats(samples);
    expect(stats.maxUnmovedWheelEvents).toBe(63);
    expect(stats.maxWheelEventsBetweenMoves).toBe(63);
  });

  test("catches a 350 ms jumping pan on both normal and sparse frames", () => {
    const normalFrames = [
      sample(0, 10),
      sample(10, 10),
      sample(20, 10),
      sample(30, 10),
      sample(32, 60),
      sample(42, 60),
      sample(52, 60),
      sample(63, 110),
    ];
    const normalStats = panMotionStats(normalFrames);
    expect(normalStats.maxUnmovedWheelEvents).toBe(30);
    expect(normalStats.maxWheelEventsBetweenMoves).toBe(32);

    const sparseFrames = [
      sample(0, 10),
      sample(16, 10),
      sample(32, 60),
      sample(48, 60),
      sample(64, 110),
    ];
    const sparseStats = panMotionStats(sparseFrames);
    expect(sparseStats.maxUnmovedWheelEvents).toBe(16);
    expect(sparseStats.maxWheelEventsBetweenMoves).toBe(32);
  });

  test("flags a slow editor that stalls for ~11 wheel events", () => {
    const samples = [
      sample(0, 10),
      sample(4, 10),
      sample(8, 10),
      sample(11, 10),
      sample(12, 28),
    ];
    const stats = panMotionStats(samples);
    expect(stats.maxUnmovedWheelEvents).toBe(11);
    expect(stats.maxWheelEventsBetweenMoves).toBe(12);
  });

  test("detects cumulative slow creep relative to the last moved position", () => {
    const samples = [
      sample(0, 10.0),
      sample(1, 10.15),
      sample(2, 10.30),
      sample(3, 10.45),
      sample(4, 10.60),
    ];
    const stats = panMotionStats(samples);
    expect(stats.maxUnmovedWheelEvents).toBe(1);
    expect(stats.maxWheelEventsBetweenMoves).toBe(2);
  });

  test("skips a single unmoved interval crossing an alternating-leg reversal", () => {
    const samples = [
      sample(40, 20),
      sample(56, 20),
      sample(70, 20),
      sample(84, 5),
    ];
    const stats = panMotionStats(samples, { legWheelEvents: 63 });
    expect(stats.skippedReversalIntervals).toBe(1);
    expect(stats.maxUnmovedWheelEvents).toBe(16);
    expect(stats.maxWheelEventsBetweenMoves).toBe(16);
  });

  test("does not skip an interval that missed an entire leg", () => {
    const samples = [
      sample(0, 48),
      sample(64, 48),
    ];
    const stats = panMotionStats(samples, { legWheelEvents: 63 });
    expect(stats.skippedReversalIntervals).toBe(0);
    expect(stats.maxUnmovedWheelEvents).toBe(64);
    expect(stats.maxWheelEventsBetweenMoves).toBe(64);
  });

  test("reports missing wheel counts and ignores unusable samples", () => {
    const samples = [
      sample(0, 10),
      sample(5, 10, { drawOk: false }),
      sample(undefined, 10),
      sample(8, 10, { centroidX: -1 }),
      sample(12, 20),
    ];
    const stats = panMotionStats(samples);
    expect(stats.usableSamples).toBe(3);
    expect(stats.wheelCountSamples).toBe(2);
    expect(stats.totalWheelEvents).toBe(12);
    expect(stats.maxWheelEventsBetweenMoves).toBe(12);
  });
});

test("installCompositedProbe counts plain canvas wheel events while running", async () => {
  const pending: Array<() => void> = [];
  const listeners = new Map<string, Array<(event: unknown) => void>>();
  const pixels = new Uint8ClampedArray([255, 0, 0, 255]);
  const surface = {
    width: 1,
    height: 1,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 1, height: 1 }),
  };
  const otherTarget = {};
  const context = {
    clearRect() {},
    drawImage() {},
    getImageData: () => ({ data: pixels }),
  };
  const readback = { width: 1, height: 1, getContext: () => context };
  const globals = {
    window: {} as Record<string, unknown>,
    document: {
      createElement: () => readback,
      querySelector: () => surface,
      addEventListener(type: string, listener: (event: unknown) => void) {
        const list = listeners.get(type) ?? [];
        list.push(listener);
        listeners.set(type, list);
      },
      removeEventListener(type: string, listener: (event: unknown) => void) {
        const list = listeners.get(type) ?? [];
        listeners.set(type, list.filter((item) => item !== listener));
      },
    },
    requestAnimationFrame: (callback: () => void) => pending.push(callback),
  };
  const dispatchWheel = (event: {
    target?: unknown;
    ctrlKey?: boolean;
    deltaX?: number;
    deltaY?: number;
  }) => {
    for (const listener of [...(listeners.get("wheel") ?? [])]) {
      listener({
        target: surface,
        ctrlKey: false,
        deltaX: 0,
        deltaY: 4.6,
        ...event,
      });
    }
  };
  const flushFrame = () => {
    for (const callback of pending.splice(0)) {
      callback();
    }
  };
  const previous = new Map(
    Object.keys(globals).map((name) =>
      [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const
    ),
  );
  for (const [name, value] of Object.entries(globals)) {
    Object.defineProperty(globalThis, name, { configurable: true, value });
  }
  try {
    const fakePage = {
      evaluate: async (callback: (argument: unknown) => unknown, argument: unknown) =>
        callback(argument),
    };
    await installCompositedProbe(fakePage as unknown as Page, {
      sampleWidth: 1,
      sampleHeight: 1,
    });
    dispatchWheel({});
    await startCompositedProbe(fakePage as unknown as Page);
    const firstProbe = globals.window.__donnerCompositedProbe as {
      samples: CompositedSample[];
      stop(): void;
    };
    expect(listeners.get("wheel")?.length).toBe(1);
    dispatchWheel({});
    dispatchWheel({ ctrlKey: true });
    dispatchWheel({ deltaX: 0, deltaY: 0 });
    dispatchWheel({ target: otherTarget });
    flushFrame();
    dispatchWheel({ deltaX: 3.2, deltaY: 0 });
    dispatchWheel({});
    flushFrame();
    expect(firstProbe.samples.map((item) => item.wheelEvents)).toEqual([1, 3]);
    await installCompositedProbe(fakePage as unknown as Page, {
      sampleWidth: 1,
      sampleHeight: 1,
    });
    expect(listeners.get("wheel")?.length ?? 0).toBe(0);
    await startCompositedProbe(fakePage as unknown as Page);
    const secondProbe = globals.window.__donnerCompositedProbe as {
      samples: CompositedSample[];
      stop(): void;
    };
    expect(listeners.get("wheel")?.length).toBe(1);
    dispatchWheel({});
    flushFrame();
    expect(firstProbe.samples.length).toBe(2);
    expect(secondProbe.samples.map((item) => item.wheelEvents)).toEqual([1]);
    secondProbe.stop();
    expect(listeners.get("wheel")?.length ?? 0).toBe(0);
  } finally {
    for (const [name, descriptor] of previous) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor);
      else Reflect.deleteProperty(globalThis, name);
    }
  }
});
