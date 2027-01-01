"""The order of builds on the remote executor, and how the workflow passes it to Bazel."""

import contextlib
import datetime
import io
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import remote_priority
from python.runfiles import runfiles

# The range that the scheduler accepts, a signed 32-bit number without its negative half.
_LARGEST = 2**31 - 1
_OLDER, _YOUNGER = "2027-01-01T16:53:00Z", "2027-01-01T16:54:00Z"
_NOW = datetime.datetime(2027, 1, 1, 17, 0, tzinfo=datetime.timezone.utc)


def _pull_request(updated_at, *labels):
    return {"pull_request": {"updated_at": updated_at, "labels": [{"name": name} for name in labels]}}


def _number(updated_at, run_class="heavy", *labels):
    return remote_priority.run_priority(_pull_request(updated_at, *labels), run_class, _NOW)


class RemotePriorityTest(unittest.TestCase):
    def test_the_older_run_of_a_class_goes_first(self):
        for run_class in ("heavy", "light"):
            with self.subTest(run_class=run_class):
                self.assertEqual(1, _number(_OLDER, run_class) - _number(_YOUNGER, run_class))

    def test_a_higher_band_goes_first_whatever_the_times(self):
        first = datetime.datetime(1970, 1, 1, tzinfo=datetime.timezone.utc)
        last = datetime.datetime(2150, 1, 1, tzinfo=datetime.timezone.utc)
        bands = (remote_priority.OTHER, remote_priority.HEAVY, remote_priority.LIGHT,
                 remote_priority.LABELLED)
        for lower, higher in zip(bands, bands[1:]):
            with self.subTest(lower=lower, higher=higher):
                self.assertLess(remote_priority.priority(lower, first),
                                remote_priority.priority(higher, last))
        self.assertGreater(remote_priority.priority(bands[0], last), 0)
        self.assertLessEqual(remote_priority.priority(bands[-1], first), _LARGEST)

    def test_light_and_labelled_runs_pass_older_heavy_ones(self):
        heavy, light = _number(_OLDER), _number(_YOUNGER, "light")
        labelled = _number(_YOUNGER, "heavy", "documentation", "ci:priority")
        self.assertEqual(sorted((heavy, light, labelled)), [heavy, light, labelled])

    def test_an_unknown_class_counts_as_heavy(self):
        for run_class in ("", "Light", "unknown"):
            with self.subTest(run_class=run_class):
                self.assertEqual(_number(_OLDER), _number(_OLDER, run_class))

    def test_a_run_without_a_pull_request_goes_last(self):
        self.assertLess(remote_priority.run_priority({"ref": "refs/heads/main"}, "light", _NOW),
                        _number(_YOUNGER))

    def test_a_time_outside_the_band_is_refused(self):
        for year in (1969, 2200):
            with self.subTest(year=year), self.assertRaisesRegex(ValueError, "out of range"):
                remote_priority.priority(remote_priority.HEAVY,
                                         datetime.datetime(year, 1, 1, tzinfo=datetime.timezone.utc))

    def _main(self, *argv, **environ):
        output = io.StringIO()
        with mock.patch.dict(os.environ, environ), contextlib.redirect_stdout(output):
            self.assertEqual(0, remote_priority.main(list(argv)))
        return int(output.getvalue())

    def test_the_command_reads_the_event_and_the_class(self):
        with tempfile.TemporaryDirectory() as work:
            event = Path(work, "event.json")
            event.write_text(json.dumps(_pull_request(_OLDER)), encoding="utf-8")
            for run_class in ("heavy", "light"):
                with self.subTest(run_class=run_class):
                    self.assertEqual(
                        _number(_OLDER, run_class),
                        self._main(GITHUB_EVENT_PATH=str(event), RUN_CLASS=run_class))

    def test_a_local_build_stands_in_line_with_the_heavy_runs(self):
        before = datetime.datetime.now(datetime.timezone.utc)
        number = self._main("--local")
        after = datetime.datetime.now(datetime.timezone.utc)
        heavy = remote_priority.HEAVY
        self.assertLessEqual(number, remote_priority.priority(heavy, before))
        self.assertGreaterEqual(number, remote_priority.priority(heavy, after))


class WorkflowTest(unittest.TestCase):
    def setUp(self):
        self.workflow = Path(runfiles.Create().Rlocation("donner/.github/workflows/main.yml")
                             ).read_text(encoding="utf-8")

    def test_the_priority_follows_the_config_whose_setting_it_replaces(self):
        step = self.workflow.split("      - name: Test Linux and macOS with native platform", 1)[1]
        step = step.split("\n      - name: ", 1)[0]
        self.assertIn("RUN_CLASS: ${{ needs.linux-self-hosted-turnstile.outputs.class }}\n", step)
        # An assignment of its own: a failed command among the arguments would not stop the step.
        self.assertIn("\n          priority=$(python3 tools/ci/remote_priority.py)\n", step)
        self.assertIn('--config=ci --config=ci-platforms --remote_execution_priority="$priority" ',
                      step)

    def test_the_turnstile_hands_its_class_on(self):
        job = self.workflow.split("\n  linux-self-hosted-turnstile:\n", 1)[1].split("    steps:\n")[0]
        self.assertIn("    outputs:\n      class: ${{ steps.classify.outputs.class }}\n", job)


if __name__ == "__main__":
    unittest.main()
