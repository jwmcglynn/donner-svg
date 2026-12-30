import {
  type CompositedSample,
  type DragRegression,
  dragRegressions,
  type DrawnDragPosition,
} from "./composited-probe";

interface Rect {
  x: number;
  y: number;
  width: number;
  height: number;
}

/** Limits of the ordering check; every use of `dragRegressions` in the drag test shares them. */
export const kDragTolerancePx = 1.0;
export const kMinimumPointerDeltaCssPx = 2.0;

/**
 * How far a drawn position can be from the pointer's path, CSS px. The editor rounds positions to
 * whole units, which costs up to 1 px at 100% zoom.
 */
const kPathToleranceCssPx = 1.25;

/** How many blank reads in a row Firefox can return, for every drag test that reads the canvas. */
export const kFirefoxMaximumBlankRun = 3;

/** How many current samples must lie between two old or blank read-backs, so flicker fails. */
export const kMinimumCurrentSamples = 5;

/**
 * How many old or blank read-backs one drag can have, as a share of its samples, but at least two.
 * The worst drag on record had two old ones among 618 samples that the position check noticed.
 * That check notices about one in four, so the drag may have had about eight, or 1.3%.
 */
export const kMaximumOldShare = 0.02;

export const kOrderingDrag = {
  dx: -140,
  dy: -70,
  reversals: 3,
  reversalAmplitudePx: 90,
} as const;

export const kOldOrderingCssPerSample = { x: 320 / 96, y: 250 / 96 };

export function orderingTrajectoryRegion(
  initial: Rect,
): Rect & { sampleWidth: number; sampleHeight: number } {
  let minDx = 0;
  let maxDx = 0;
  let minDy = 0;
  let maxDy = 0;
  // Bound the exact continuous path used by dragStream. 4096 subdivisions put the largest
  // unsampled gap below 0.25 CSS px; the 4px AA/selection margin dominates that gap.
  for (let step = 0; step <= 4096; ++step) {
    const fraction = step / 4096;
    const swing = Math.sin(fraction * Math.PI * kOrderingDrag.reversals);
    const dx = kOrderingDrag.dx * fraction + kOrderingDrag.reversalAmplitudePx * swing;
    const dy = kOrderingDrag.dy * fraction + kOrderingDrag.reversalAmplitudePx * 0.5 * swing;
    minDx = Math.min(minDx, dx);
    maxDx = Math.max(maxDx, dx);
    minDy = Math.min(minDy, dy);
    maxDy = Math.max(maxDy, dy);
  }
  const margin = 4;
  const region = {
    x: initial.x + minDx - margin,
    y: initial.y + minDy - margin,
    width: initial.width + maxDx - minDx + margin * 2,
    height: initial.height + maxDy - minDy + margin * 2,
  };
  return {
    ...region,
    sampleWidth: Math.ceil(region.width / kOldOrderingCssPerSample.x),
    sampleHeight: Math.ceil(region.height / kOldOrderingCssPerSample.y),
  };
}

/**
 * Confirm a centroid-based ordering candidate using the filled body below the position chip.
 * The chip can cover the blue rectangle's top edge as it enters the artboard corner. Its first
 * appearance changes both the full blue centroid and the quantized top extent, even when the
 * unoccluded body holds its position. A genuine older frame moves the body's side and bottom
 * edges too. Missing or insufficient retained pixels keep the original violation fail-closed.
 */
export function confirmBlueBodyRegressions(
  candidates: readonly DragRegression[],
  bodies: ReadonlyArray<readonly [CompositedSample, CompositedSample] | null>,
  trace: ReadonlyArray<readonly [number, number, number]>,
  maxLatencyMs: number,
): DragRegression[] {
  return candidates.filter((_, index) => {
    const pair = bodies[index];
    return pair === null
      || dragRegressions(
          pair,
          trace,
          kDragTolerancePx,
          kMinimumPointerDeltaCssPx,
          maxLatencyMs,
        ).length > 0;
  });
}

/** What the page recorded around a drag, for `judgeReadbacks`. */
export interface ReadbackEvidence {
  /** Samples of a probe with `frameNumberCss`. */
  samples: readonly CompositedSample[];
  drawnDragPositions: readonly DrawnDragPosition[] | null;
  /** Where the pointer pressed, CSS px. */
  press: { x: number; y: number };
  trace: ReadonlyArray<readonly [number, number, number]>;
  /** Read-back px per CSS px. */
  readbackScale: { x: number; y: number };
}

/** One sample that shows an older frame than a sample before it, or no picture. */
export interface OldReadback {
  sampleIndex: number;
  /** The frame that it shows, or null for a read without a finished picture. */
  frame: number | null;
  /** The newest frame that a sample showed before. */
  newestFrame: number;
  /** Time since a sample last showed that frame or an earlier one, or null if none did. */
  ageMs: number | null;
}

export interface ReadbackVerdict {
  oldReadbacks: OldReadback[];
  /** All samples, with the old read-backs marked as unusable. */
  samples: CompositedSample[];
  /** Everything that makes the drag fail. */
  problems: string[];
  /** The numbers behind the limits, for the log and the failure text. */
  summary: string;
}

/** Whether a read returned no picture at all; the threshold is the one of the probe's retry. */
const isBlank = (sample: CompositedSample): boolean => !sample.drawOk || sample.meanAlpha < 40;

/**
 * The whole number of the frame that a sample shows, or null if it shows none: the read is blank,
 * or the GPU was still drawing the frame. The picture has only the low 12 bits; the frame lies near
 * the one that the editor completed last.
 */
function shownFrame(sample: CompositedSample): number | null {
  const { pictureFrame, presentedFrame } = sample;
  if (pictureFrame == null || isBlank(sample)) return null;
  const near = presentedFrame?.frameId ?? pictureFrame;
  const ahead = (pictureFrame - near % 4096 + 4096 + 2048) % 4096 - 2048;
  return near + ahead;
}

/**
 * Old and blank reads from sample `first` on, and what they do not excuse. One old read or one run
 * of blank reads is one event. A picture without a readable number counts as a blank read.
 */
function findOldReadbacks(samples: readonly CompositedSample[], first: number) {
  const oldReadbacks: OldReadback[] = [];
  const problems: string[] = [];
  const current: Array<{ frame: number; t: number }> = [];
  let newestFrame = 0;
  let events = 0;
  let smallestDistance = Infinity;
  let largestLag = 0;
  let currentRun = kMinimumCurrentSamples;
  let blankRun = 0;
  for (let sampleIndex = first; sampleIndex < samples.length; ++sampleIndex) {
    const sample = samples[sampleIndex];
    const frame = shownFrame(sample);
    if (frame !== null && frame >= newestFrame) {
      newestFrame = frame;
      current.push({ frame, t: sample.t });
      ++currentRun;
      blankRun = 0;
      // How many samples ago the editor had completed no newer frame than this one.
      let lag = 0;
      while (
        lag < sampleIndex && (samples[sampleIndex - lag].presentedFrame?.frameId ?? 0) > frame
      ) ++lag;
      largestLag = Math.max(largestLag, lag);
      continue;
    }
    const before = frame === null ? undefined : current.findLast((shown) => shown.frame <= frame);
    oldReadbacks.push({
      sampleIndex,
      frame,
      newestFrame,
      ageMs: before === undefined ? null : sample.t - before.t,
    });
    blankRun = frame === null ? blankRun + 1 : 0;
    if (blankRun === kFirefoxMaximumBlankRun + 1) {
      problems.push(
        `more than ${kFirefoxMaximumBlankRun} blank reads end at sample ${sampleIndex}`,
      );
    }
    if (blankRun > 1) continue;
    if (currentRun < kMinimumCurrentSamples) {
      problems.push(
        `sample ${sampleIndex} shows ${frame === null ? "nothing" : `frame ${frame}`} only`
          + ` ${currentRun} current samples after another old or blank read-back`,
      );
    }
    if (events > 0) smallestDistance = Math.min(smallestDistance, currentRun);
    ++events;
    currentRun = 0;
  }

  const limit = Math.max(2, Math.floor(samples.length * kMaximumOldShare));
  if (events > limit) {
    problems.push(`${events} old or blank read-backs; this drag can have at most ${limit}`);
  }
  // The shape rests before the probe stops, so the canvas has had time to show completed frames.
  const last = samples[samples.length - 1];
  const settled = samples[Math.max(first, samples.length - 1 - kMinimumCurrentSamples)];
  const due = Math.max(newestFrame, settled.presentedFrame?.frameId ?? 0);
  const lastFrame = shownFrame(last);
  if (lastFrame === null || lastFrame < due) {
    problems.push(
      `the last sample shows ${lastFrame ?? "nothing"} instead of frame ${due} or later`,
    );
  }
  const summary = `${events} old or blank read-backs (limit ${limit}) in ${samples.length} samples,`
    + ` smallest distance ${events > 1 ? `${smallestDistance} current samples` : "none"},`
    + ` shown frame at most ${largestLag} samples behind the completed one`;
  return { oldReadbacks, problems, summary };
}

interface Point {
  x: number;
  y: number;
}

/** Where a recorded frame shows the dragged layer, CSS px. */
interface DrawnFrame extends Point {
  frameId: number;
  /** Whether the position comes from the pointer's path, because the frame is outside the drag. */
  atRest: boolean;
}

/**
 * Follow the pointer's path with the drawn positions.
 *
 * The layer keeps its distance from the pointer, so its positions are the pointer's path moved by
 * one offset, in order; frames can skip points. The first recorded position can belong to any point
 * of the path, because the editor need not draw a frame at the press.
 *
 * @returns The path's point of the first position, and the first frame off the path, if any.
 */
function followPath(
  frames: readonly DrawnFrame[],
  path: readonly Point[],
): { origin: Point; offPath: DrawnFrame | undefined } {
  let best = { origin: path[0], matched: 0 };
  for (const origin of path) {
    let point = 0;
    const end = frames.findIndex((frame) => {
      while (
        point < path.length
        && Math.max(
            Math.abs(path[point].x - origin.x - (frame.x - frames[0].x)),
            Math.abs(path[point].y - origin.y - (frame.y - frames[0].y)),
          ) > kPathToleranceCssPx
      ) ++point;
      return point === path.length;
    });
    if (end < 0) return { origin, offPath: undefined };
    if (end > best.matched) best = { origin, matched: end };
  }
  return { origin: best.origin, offPath: frames[best.matched] };
}

/**
 * The editor's record from `firstFrame` on, and why it is incomplete or out of order. `frames` is
 * null if the positions do not follow the path, because then they say nothing about the pictures.
 */
function readEditorRecord(
  { drawnDragPositions, press, trace }: ReadbackEvidence,
  firstFrame: number,
): { frames: DrawnFrame[] | null; problems: string[] } {
  const record = (drawnDragPositions ?? []).filter(({ frameId }) => frameId >= firstFrame);
  const start = record.findIndex(({ x }) => x !== null);
  if (start < 0) return { frames: null, problems: ["the editor recorded no positions"] };
  const end = record.findLastIndex(({ x }) => x !== null);

  const problems: string[] = [];
  record.forEach(({ frameId, x, presented, admissionSequence }, index) => {
    // A sample can miss the document in such a frame, and that alone counts only as a blank read.
    if (!presented) problems.push(`the editor did not present all of frame ${frameId}`);
    if (index > 0 && admissionSequence !== record[index - 1].admissionSequence + 1) {
      problems.push(`the editor record misses frames before ${frameId}`);
    }
    if (index > 0 && frameId < record[index - 1].frameId) {
      problems.push(`the editor completed frame ${frameId} after a newer one`);
    }
    if (index > start && index < end && x === null) {
      problems.push(`the editor recorded no position for frame ${frameId}`);
    }
  });

  const drawn = record.flatMap(({ frameId, x, y, zoom }): DrawnFrame[] =>
    x === null || y === null ? [] : [{ frameId, x: x * zoom, y: y * zoom, atRest: false }]
  );
  const path = [press, ...trace.map(([, x, y]) => ({ x, y }))];
  const { origin, offPath } = followPath(drawn, path);
  if (offPath !== undefined) {
    problems.push(
      `the editor drew frame ${offPath.frameId} off the pointer's path or out of order`,
    );
    return { frames: null, problems };
  }
  const rest = ({ frameId }: DrawnDragPosition, pointer: Point): DrawnFrame => ({
    frameId,
    x: drawn[0].x + pointer.x - origin.x,
    y: drawn[0].y + pointer.y - origin.y,
    atRest: true,
  });
  return {
    frames: [
      ...record.slice(0, start).map((entry) => rest(entry, press)),
      ...drawn,
      ...record.slice(end + 1).map((entry) => rest(entry, path[path.length - 1])),
    ],
    problems,
  };
}

/** Samples whose shape is not where the editor drew it in the frame that the sample shows. */
function findMisplacedPictures(
  { samples, readbackScale }: ReadbackEvidence,
  first: number,
  firstFrame: number,
  frames: readonly DrawnFrame[],
): string[] {
  const problems: string[] = [];
  const positions = new Map(frames.map((frame) => [frame.frameId, frame]));
  const offsets: Array<{ sampleIndex: number; frame: DrawnFrame; x: number; y: number }> = [];
  for (let sampleIndex = first; sampleIndex < samples.length; ++sampleIndex) {
    const sample = samples[sampleIndex];
    const frameId = shownFrame(sample);
    // The record is read from the first sample's frame on; an older frame can only be an old read.
    if (frameId === null || frameId < firstFrame) continue;
    const frame = positions.get(frameId);
    if (frame === undefined) {
      problems.push(`the editor record has no frame ${frameId}, which sample ${sampleIndex} shows`);
      continue;
    }
    // Chrome can cover the top and left edges of the shape, so compare the other two.
    offsets.push({
      sampleIndex,
      frame,
      x: sample.coloredMinX + sample.coloredWidth - frame.x * readbackScale.x,
      y: sample.coloredMinY + sample.coloredHeight - frame.y * readbackScale.y,
    });
  }
  const median = (values: number[]): number => values.sort((a, b) => a - b)[values.length >> 1];
  const inDrag = offsets.filter(({ frame }) => !frame.atRest);
  const x = median(inDrag.map((offset) => offset.x));
  const y = median(inDrag.map((offset) => offset.y));
  for (const { sampleIndex, frame, ...offset } of offsets) {
    // A position from the path is only as exact as the path check.
    const pathError = frame.atRest ? kPathToleranceCssPx : 0;
    const matches = Math.abs(offset.x - x) <= kDragTolerancePx + pathError * readbackScale.x
      && Math.abs(offset.y - y) <= kDragTolerancePx + pathError * readbackScale.y;
    if (!matches) {
      problems.push(
        `sample ${sampleIndex} does not show the shape where the editor drew it in frame`
          + ` ${frame.frameId}`,
      );
    }
  }
  return problems;
}

/**
 * Find the old read-backs of a drag by the frame number in each picture, and everything that they
 * do not explain.
 *
 * `drawImage` from the editor's canvas in Firefox sometimes returns a picture from a few hundred
 * milliseconds earlier, or none, for one read, although the editor drew newer frames. An older
 * picture carries the number of the older frame that it shows. On a busy machine the picture can
 * also be of a frame that the GPU is still drawing, for example with only the checkerboard, and
 * without the number. Such a read is left out of the returned samples' position check; the samples
 * around it are still compared. These fail:
 *
 *  - two such reads with fewer than `kMinimumCurrentSamples` current ones between them, except a
 *    run of up to `kFirefoxMaximumBlankRun` blank ones, and more of them than `kMaximumOldShare`;
 *  - a last sample that is older than what was shown or completed shortly before;
 *  - a first picture without a readable number;
 *  - a picture with a number, but without the shape where the editor drew it in that frame;
 *  - a frame that the editor drew out of order or did not present completely, whether or not a
 *    sample saw it.
 */
export function judgeReadbacks(evidence: ReadbackEvidence): ReadbackVerdict {
  const samples = [...evidence.samples];
  // Until the first picture there is nothing to go back to, and the probe does not retry a read.
  const first = samples.findIndex((sample) => !isBlank(sample));
  if (first < 0) {
    const summary = `${samples.length} samples`;
    return { oldReadbacks: [], samples, problems: ["no sample shows a picture"], summary };
  }

  const { oldReadbacks, problems, summary } = findOldReadbacks(samples, first);
  const firstFrame = shownFrame(samples[first]) ?? 0;
  if (samples[first].pictureFrame == null) {
    problems.push(`sample ${first}, the first picture, has no readable frame number`);
  }
  const record = readEditorRecord(evidence, firstFrame);
  problems.push(...record.problems);
  if (record.frames !== null) {
    problems.push(...findMisplacedPictures(evidence, first, firstFrame, record.frames));
  }
  for (const { sampleIndex } of oldReadbacks) {
    samples[sampleIndex] = { ...samples[sampleIndex], drawOk: false };
  }
  return { oldReadbacks, samples, problems, summary };
}
