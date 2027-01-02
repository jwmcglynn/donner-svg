import { expect, type Page } from "@playwright/test";
import type { GesturePoint } from "./gesture-streams";
import { scaledMs } from "./test-timing";

/**
 * Wait until the editor has a selection and nothing left to do: no click that it still has to
 * handle, no drag, no document render that runs or is due, and no frame that the GPU still draws.
 *
 * All fields come from the editor's own frame, so this needs no quiet time. A click or a drag that
 * the page has dispatched but the editor has not seen yet does not show here. Call this only after
 * the selection that the click makes, or after the end of the drag, has been seen.
 */
export async function expectSelectionAndIdle(page: Page, message: string): Promise<void> {
  await expect.poll(
    () =>
      page.evaluate(() => {
        const state = window as unknown as {
          __donnerInteractionStats?: {
            selectedCount?: number;
            pendingClick?: boolean;
            dragging?: boolean;
            workerBusy?: boolean;
            renderRequestPending?: boolean;
          };
          __donnerPresentationQueueStats?: { framesInFlight?: number };
        };
        const interaction = state.__donnerInteractionStats;
        return {
          selected: (interaction?.selectedCount ?? 0) > 0,
          pendingClick: interaction?.pendingClick,
          dragging: interaction?.dragging,
          workerBusy: interaction?.workerBusy,
          renderRequestPending: interaction?.renderRequestPending,
          framesInFlight: state.__donnerPresentationQueueStats?.framesInFlight,
        };
      }),
    { message, timeout: scaledMs(6_000), intervals: [16, 25, 50, 100] },
  ).toEqual({
    selected: true,
    pendingClick: false,
    dragging: false,
    workerBusy: false,
    renderRequestPending: false,
    framesInFlight: 0,
  });
}

/**
 * A point of the same shape to press after the click at `clicked`.
 *
 * ImGui counts a press as a double click if it comes soon after the click and less than 6 pixels
 * away from it, and a double click on a shape in a group opens the group instead of starting a
 * drag. The distance makes the time irrelevant.
 */
export function dragPressNear(clicked: GesturePoint): GesturePoint {
  return { x: clicked.x, y: clicked.y - 12 };
}
