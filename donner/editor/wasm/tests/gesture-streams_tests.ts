import type { Page } from "@playwright/test";
import assert from "node:assert/strict";
import { type TestContext, test } from "node:test";
import { burstZoomStorm, dragStream, waitForAppliedPointer } from "./gesture-streams";

// The waits of the gesture helpers, driven without a browser: the page functions run in this
// process against a fake window whose clock only moves with its animation frames and timers.

const kFrameMs = 16;

interface FakeState {
  __donnerInteractionStats?: {
    pointerX?: number;
    pointerY?: number;
    viewportSettlePending?: boolean;
    renderRequestPending?: boolean;
    workerBusy?: boolean;
  };
  __donnerPresentationQueueStats?: { framesInFlight?: number };
  __donnerViewportStats?: { zoom?: number };
}

interface DispatchedEvent {
  type: string;
  clientX: number;
  clientY: number;
  frame: number;
}

/** A page whose animation frame number `frame` starts with a call of `onFrame(frame)`. */
function installFakePage(t: TestContext, onFrame: (frame: number) => void) {
  const state: FakeState = {};
  const events: DispatchedEvent[] = [];
  const moves: Array<{ x: number; y: number; frame: number }> = [];
  let now = 1_000;
  let frame = 0;
  class FakeEvent {
    readonly type: string;
    constructor(type: string, init: object) {
      this.type = type;
      Object.assign(this, init);
    }
  }
  const canvas = {
    dispatchEvent: (event: DispatchedEvent) => {
      events.push({ type: event.type, clientX: event.clientX, clientY: event.clientY, frame });
    },
  };
  const globals: Record<string, unknown> = {
    window: state,
    document: { getElementById: () => canvas },
    performance: { now: () => now },
    PointerEvent: FakeEvent,
    MouseEvent: FakeEvent,
    WheelEvent: Object.assign(class extends FakeEvent {}, { DOM_DELTA_PIXEL: 0 }),
    setTimeout: (callback: () => void, delayMs: number) => {
      queueMicrotask(() => {
        now += delayMs;
        callback();
      });
    },
    requestAnimationFrame: (callback: () => void) => {
      queueMicrotask(() => {
        now += kFrameMs;
        frame += 1;
        onFrame(frame);
        callback();
      });
    },
  };
  for (const [name, value] of Object.entries(globals)) {
    const previous = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { configurable: true, writable: true, value });
    t.after(() => {
      if (previous === undefined) Reflect.deleteProperty(globalThis, name);
      else Object.defineProperty(globalThis, name, previous);
    });
  }
  const page = {
    evaluate: async (callback: (argument: unknown) => unknown, argument: unknown) =>
      callback(argument),
    mouse: {
      move: async (x: number, y: number) => {
        moves.push({ x, y, frame });
      },
    },
  } as unknown as Page;
  return { page, state, events, moves, currentFrame: () => frame };
}

test("an applied pointer ends the wait in the frame that applies it", async (t) => {
  const fake = installFakePage(t, (frame) => {
    if (frame === 3) fake.state.__donnerInteractionStats = { pointerX: 101, pointerY: 50 };
  });
  await waitForAppliedPointer(fake.page, { x: 100, y: 50 }, { timeoutMs: 5_000, message: "aim" });
  assert.equal(fake.currentFrame(), 3);
  assert.deepEqual(fake.moves, [], "a move that arrives is not repeated");
});

test("a lost pointer move is sent again", async (t) => {
  const fake = installFakePage(t, () => {
    const repeated = fake.moves.at(-1);
    fake.state.__donnerInteractionStats = { pointerX: repeated?.x ?? 7, pointerY: repeated?.y ?? 8 };
  });
  await waitForAppliedPointer(fake.page, { x: 100, y: 50 }, { timeoutMs: 5_000, message: "aim" });
  // 16 frames of 16 ms are the first that reach the 250 ms after which the move is repeated.
  assert.deepEqual(fake.moves, [{ x: 100, y: 50, frame: 16 }]);
  assert.equal(fake.currentFrame(), 17);
});

test("a pointer that is never applied fails with its last position", async (t) => {
  const fake = installFakePage(t, () => {
    fake.state.__donnerInteractionStats = { pointerX: 7, pointerY: 8 };
  });
  await assert.rejects(
    waitForAppliedPointer(fake.page, { x: 100, y: 50 }, { timeoutMs: 600, message: "aim" }),
    /aim: the editor never applied the pointer move to \(100, 50\); last applied pointer \(7, 8\)/,
  );
  assert.equal(fake.moves.length, 2, "the move is repeated every 250 ms until the deadline");
});

test("a drag presses only after the editor has applied the hover", async (t) => {
  const fake = installFakePage(t, (frame) => {
    if (frame === 9) fake.state.__donnerInteractionStats = { pointerX: 30, pointerY: 40 };
  });
  await dragStream(fake.page, { x: 30, y: 40 }, { durationMs: 100, dx: 10, dy: 0, jitterPx: 0 });
  const hover = { clientX: 30, clientY: 40, frame: 0 };
  const press = { clientX: 30, clientY: 40, frame: 9 };
  assert.deepEqual(fake.events.slice(0, 4), [
    { type: "pointermove", ...hover },
    { type: "mousemove", ...hover },
    { type: "pointerdown", ...press },
    { type: "mousedown", ...press },
  ]);
  assert.deepEqual(fake.events.at(-1), { type: "mouseup", clientX: 40, clientY: 40, frame: 9 });
});

/** The state of an editor at `zoom` with nothing left to do. */
function publishSettled(state: FakeState, zoom: number): void {
  state.__donnerInteractionStats = {
    viewportSettlePending: false,
    renderRequestPending: false,
    workerBusy: false,
  };
  state.__donnerPresentationQueueStats = { framesInFlight: 0 };
  state.__donnerViewportStats = { zoom };
}

const kSmallStorm = { bursts: 1, notchesPerBurst: 2, settledFrames: 4 };

// Each row is the work that the editor still reports in the frames 3 to 5 after the first burst. The
// second burst may only start after four settled frames in a row, the frames 6 to 9.
const kPendingWork: Record<string, (state: FakeState, frame: number) => void> = {
  "a due viewport commit": (state) => state.__donnerInteractionStats!.viewportSettlePending = true,
  "a due render": (state) => state.__donnerInteractionStats!.renderRequestPending = true,
  "a busy worker": (state) => state.__donnerInteractionStats!.workerBusy = true,
  "a frame on the GPU": (state) => state.__donnerPresentationQueueStats!.framesInFlight = 1,
  // The zoom comes back to its final value in frame 5, which is the last change.
  "a zoom that still changes": (state, frame) =>
    state.__donnerViewportStats!.zoom = frame < 5 ? 0.75 + frame / 100 : 0.5,
};
for (const [name, reportPendingWork] of Object.entries(kPendingWork)) {
  test(`a zoom burst waits for ${name}`, async (t) => {
    const wheelFrames = () =>
      fake.events.filter(({ type }) => type === "wheel").map(({ frame }) => frame);
    const fake = installFakePage(t, (frame) => {
      if (wheelFrames().length > kSmallStorm.notchesPerBurst) {
        publishSettled(fake.state, 1);
      } else if (frame >= 2) {
        publishSettled(fake.state, 0.5);
        if (frame >= 3 && frame <= 5) reportPendingWork(fake.state, frame);
      }
    });
    publishSettled(fake.state, 1);
    await burstZoomStorm(fake.page, { x: 1, y: 2 }, kSmallStorm);
    assert.deepEqual(wheelFrames(), [0, 0, 9, 9]);
  });
}

test("a zoom burst that changes nothing fails with the last state", async (t) => {
  const fake = installFakePage(t, () => {});
  publishSettled(fake.state, 1);
  await assert.rejects(
    burstZoomStorm(fake.page, { x: 1, y: 2 }, kSmallStorm),
    /did not settle after a burst from zoom 1; last state \{"zoom":1,"viewportSettlePending":false/,
  );
});
