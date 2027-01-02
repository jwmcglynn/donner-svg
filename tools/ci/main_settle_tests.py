"""Simulates series of pushes to main with a fake clock and a fake GitHub."""

import contextlib
import datetime
import io
import json
import unittest

from tools.ci import main_settle
from tools.ci.main_settle import (CANCEL_GRACE_SECONDS, LISTING_SECONDS, MAX_SERIES_SECONDS,
                                  SETTLE_SECONDS, Run)

START = 1_800_000_000


def _run(number, seconds, finished=False):
    """Run `number`, pushed `seconds` after START. Its ID is 1000 more than its number."""
    return Run(id=1000 + number, number=number, created=START + seconds, finished=finished)


def _listing(*runs, attempt=1):
    return json.dumps({"workflow_runs": [{
        "id": run.id, "run_number": run.number, "run_attempt": attempt,
        "status": "completed" if run.finished else "in_progress",
        "created_at": datetime.datetime.fromtimestamp(
            run.created, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    } for run in runs]})


class Clock:
    """A clock that only moves when somebody sleeps."""

    def __init__(self, seconds):
        self.now = START + seconds

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds

    @property
    def elapsed(self):
        return self.now - START


def _cancelled(listings, clock):
    """Returns the IDs of the runs that a push cancels, for `listings` by workflow file."""
    cancelled = []

    def gh(*args):
        if args[:2] == ("--method", "POST"):
            cancelled.append(int(args[2].removesuffix("/cancel").rsplit("/", 1)[1]))
            return ""
        path, _, query = args[0].partition("?")
        assert "branch=main&event=push" in query, query
        return listings.get(path.split("/")[-2], _listing())

    main_settle.cancel("owner/repository", gh, clock)
    return cancelled


class RuleTest(unittest.TestCase):
    def test_a_single_push_waits_two_minutes(self):
        run = _run(5, 0)
        self.assertEqual(main_settle.start_time(run, [run]), START + SETTLE_SECONDS)
        self.assertFalse(main_settle.superseded(run, [run]))

    def test_a_push_during_the_wait_supersedes_the_older_one_only(self):
        older, newer = _run(5, 0), _run(6, SETTLE_SECONDS - 1)
        self.assertTrue(main_settle.superseded(older, [newer, older]))
        self.assertFalse(main_settle.superseded(newer, [newer, older]))

    def test_a_push_after_the_wait_lets_the_older_run_finish(self):
        older, newer = _run(5, 0), _run(6, SETTLE_SECONDS)
        self.assertFalse(main_settle.superseded(older, [newer, older]))

    def test_a_finished_newer_run_supersedes_nothing(self):
        # Someone cancelled the newer run by hand, so only the older one can still test main.
        older, newer = _run(5, 0), _run(6, 30, finished=True)
        self.assertFalse(main_settle.superseded(older, [newer, older]))

    def test_a_long_series_starts_after_the_limit(self):
        gap = SETTLE_SECONDS - 20
        runs = [_run(number, number * gap) for number in range(20)]
        waits = [main_settle.start_time(run, runs) - run.created for run in runs]
        before_limit = [wait for run, wait in zip(runs, waits)
                        if run.created + SETTLE_SECONDS <= START + MAX_SERIES_SECONDS]
        self.assertEqual(set(before_limit), {SETTLE_SECONDS})
        self.assertEqual(set(waits[len(before_limit) + 1:]), {0})
        started = [run.number for run in runs[:-1] if not main_settle.superseded(run, runs)]
        self.assertLessEqual(runs[started[0]].created - START, MAX_SERIES_SECONDS)

    def test_a_pause_starts_a_new_series(self):
        runs = [_run(number, number * 60) for number in range(20)]
        late = _run(20, runs[-1].created - START + SETTLE_SECONDS)
        self.assertEqual(main_settle.start_time(late, [late, *runs]), late.created + SETTLE_SECONDS)


class WaitTest(unittest.TestCase):
    def _wait(self, run, listings, clock):
        """Runs `wait`, which reads the next entry of `listings` each time and then the last one."""
        listings = list(listings)
        main_settle.wait(run.id, lambda: listings.pop(0) if len(listings) > 1 else listings[0],
                         clock, clock.sleep)
        return clock.elapsed

    def test_waits_for_the_rest_of_the_two_minutes(self):
        run = _run(5, 0)
        self.assertEqual(self._wait(run, [[run]], Clock(9)), SETTLE_SECONDS + LISTING_SECONDS)

    def test_a_run_that_waited_behind_a_long_one_starts_at_once(self):
        run = _run(5, 0)
        self.assertEqual(self._wait(run, [[run]], Clock(1800)), 1800)

    def test_a_superseded_run_stays_until_it_is_cancelled(self):
        older, newer = _run(5, 0), _run(6, 30)
        end = self._wait(older, [[older], [newer, older]], Clock(5))
        # Nobody cancels it here. It tests its commit in the end instead of waiting forever.
        self.assertGreaterEqual(end, SETTLE_SECONDS + CANCEL_GRACE_SECONDS)
        self.assertLess(end, SETTLE_SECONDS + CANCEL_GRACE_SECONDS + 60)

    def test_one_failed_request_changes_nothing(self):
        run = _run(5, 0)
        for listings in ([None, [run]], [[_run(4, -500)], [run]], [[run], None, [run]]):
            with self.subTest(listings=listings):
                self.assertEqual(self._wait(run, listings, Clock(5)),
                                 SETTLE_SECONDS + LISTING_SECONDS)

    def test_starts_without_an_answer_only_when_it_cannot_be_cancelled_any_more(self):
        older, newer = _run(5, 0), _run(6, 30)
        for listings in ([None], [[newer]], [[older], None]):
            with self.subTest(listings=listings):
                clock = Clock(5)
                end = self._wait(older, listings, clock)
                self.assertLess(end, SETTLE_SECONDS + CANCEL_GRACE_SECONDS + 60)
                self.assertEqual(_cancelled({"main.yml": _listing(older, newer)}, clock), [])

    def test_a_run_is_never_cancelled_after_it_has_started(self):
        older, cancelled = _run(5, 0), 0
        # The newer push comes at any second, GitHub lists its run late, and that run cancels late.
        for pushed in range(1, SETTLE_SECONDS + 60):
            for listed in (0, LISTING_SECONDS // 2, LISTING_SECONDS):
                newer, clock = _run(6, pushed), Clock(5)
                with contextlib.redirect_stdout(io.StringIO()):
                    main_settle.wait(
                        older.id, lambda: [newer, older]
                        if clock.elapsed >= newer.created - START + listed else [older],
                        clock, clock.sleep)
                    for late in range(0, 2 * (SETTLE_SECONDS + CANCEL_GRACE_SECONDS), 10):
                        when = Clock(pushed + late)
                        if _cancelled({"main.yml": _listing(older, newer)}, when):
                            cancelled += 1
                            self.assertLess(when.elapsed, clock.elapsed, (pushed, listed, late))
        self.assertGreater(cancelled, 0)


class CancelTest(unittest.TestCase):
    def test_seven_merges_in_eighty_seconds_leave_the_last_run(self):
        runs = [_run(number, number * 13) for number in range(7)]
        # The concurrency group has already replaced the runs between the first and the last one.
        runs = [runs[0]] + [_run(r.number, r.created - START, True) for r in runs[1:-1]] + runs[-1:]
        self.assertEqual(_cancelled({"main.yml": _listing(*runs)}, Clock(80)), [runs[0].id])

    def test_a_run_that_tests_already_is_not_cancelled(self):
        runs = _listing(_run(5, 0), _run(6, SETTLE_SECONDS + 1))
        self.assertEqual(_cancelled({"main.yml": runs}, Clock(SETTLE_SECONDS + 5)), [])

    def test_a_late_cancellation_leaves_a_run_that_may_have_started(self):
        runs, last = _listing(_run(5, 0), _run(6, 30)), SETTLE_SECONDS + CANCEL_GRACE_SECONDS
        self.assertEqual(_cancelled({"main.yml": runs}, Clock(last - 1)), [1005])
        self.assertEqual(_cancelled({"main.yml": runs}, Clock(last)), [])

    def test_reruns_are_neither_cancelled_nor_counted(self):
        first, rerun = _run(6, 30), _run(5, 0)
        both = json.dumps({"workflow_runs":
                           json.loads(_listing(first))["workflow_runs"]
                           + json.loads(_listing(rerun, attempt=2))["workflow_runs"]})
        self.assertEqual(_cancelled({"main.yml": both}, Clock(40)), [])
        self.assertEqual(main_settle.parse_runs(both), [first])

    def test_each_workflow_is_checked_even_if_one_cannot_be_read(self):
        pair = _listing(_run(5, 0), _run(6, 30))
        self.assertEqual(
            _cancelled({"cmake.yml": None, "gcc_consumer.yml": '{"message": "no"}',
                        "main.yml": pair}, Clock(40)), [1005])


if __name__ == "__main__":
    unittest.main()
