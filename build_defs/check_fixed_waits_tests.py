"""Tests for build_defs/check_fixed_waits.py."""

import contextlib
import io
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from build_defs import check_fixed_waits as check

_TEST = "donner/base/tests/Example_tests.cc"
_OTHER = "donner/base/tests/Other_tests.cc"
_SLEEP = "std::this_thread::sleep_for(std::chrono::milliseconds(5));\n"

# Every kind of wait, each as (path, line of code, kind).
_FIXED_WAITS = (
    (_TEST, "std::this_thread::sleep_for(std::chrono::milliseconds(5));", "sleep"),
    (_TEST, "std::this_thread::sleep_for(kPollInterval);", "sleep"),
    (_TEST, "std::this_thread::sleep_until(soon);", "sleep"),
    (_TEST, "usleep(100);", "sleep"),
    (_TEST, "nanosleep(&duration, nullptr);", "sleep"),
    (_TEST, "sleep(1);", "sleep"),
    (_TEST, "poll(nullptr, 0, 10);", "sleep"),
    (_TEST, "done.wait_for(std::chrono::milliseconds(100));", "short time limit"),
    (_TEST, "cv.wait_for(lock,\n            2s, [&] { return ready; });", "short time limit"),
    (_TEST, "cv.wait_until(lock, start + std::chrono::seconds(2));", "short time limit"),
    (_TEST, "worker.setReplayRenderDelayForTesting(std::chrono::milliseconds(75));",
     "delay in the code under test"),
    (_TEST, "BeginDelayedRender(shell, 500ms);", "delay in the code under test"),
    (_TEST, "configureMockForCaching(std::chrono::milliseconds(10));",
     "delay in the code under test"),
    (_TEST, "auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);",
     "short deadline"),
    ("donner/editor/wasm/tests/smoke.spec.ts", "await page.waitForTimeout(500);", "sleep"),
    ("donner/editor/wasm/tests/helper.mjs",
     "await new Promise((resolve) => setTimeout(resolve, 20));", "sleep"),
    ("donner/editor/wasm/tests/helper.cjs", "setTimeout(done, 20);", "sleep"),
    ("donner/editor/wasm/tests/helper.mjs", '{ type: "pause", duration: 50 },', "sleep"),
    ("donner/editor/wasm/tests/smoke.spec.ts",
     'await page.goto(url, { waitUntil: "networkidle" });', "network idle"),
    ("tools/example_tests.py", "time.sleep(0.05)", "sleep"),
    ("tools/example_tests.py", "await asyncio.sleep(1)", "sleep"),
    ("tools/example_tests.py", "threading.Event().wait(5)", "sleep"),
    ("tools/example_tests.py", "script = 'exec sleep 300'", "sleep in a script"),
    ("tools/example_tests.py", "process.wait(timeout=0.3)", "short time limit"),
    ("tools/example_tests.py", "select.select([pipe], [], [], 0.5)", "short time limit"),
    ("tools/example_tests.sh", "while ! test -f ready; do sleep 1; done", "sleep"),
    ("tools/example_tests.sh", 'sleep "${seconds}" &', "sleep"),
)

_NO_FIXED_WAITS = (
    # Waits for a state, with a guard that only ends a hang.
    (_TEST, "EXPECT_TRUE(WaitUntil([&] { return worker.idle(); }));"),
    (_TEST, "ready.wait_until(HangGuard().deadline());"),
    (_TEST, "done.wait_for(kHangGuard);"),
    (_TEST, "waiting.wait_for(std::chrono::milliseconds::zero());"),
    # Work that is held until the test releases it.
    (_TEST, "worker.setReplayRenderDelayForTesting(kUnelapsedDelay);"),
    (_TEST, "worker.setReplayRenderDelayForTesting(std::chrono::milliseconds(0));"),
    # A name or a comment is no wait.
    (_TEST, "simulation.sleep();"),
    (_TEST, "// A sleep_for(1ms) here would hide the race."),
    (_TEST, "/* usleep(1)\n   sleep(1) */"),
    ("donner/editor/wasm/tests/smoke.spec.ts", "await expect.poll(readState).toBe('idle');"),
    ("donner/editor/wasm/tests/smoke.spec.ts", "test.setTimeout(60000);"),
    ("donner/editor/wasm/tests/smoke.spec.ts", "// page.waitForTimeout(500)"),
    ("donner/editor/wasm/tests/helper.mjs",
     'timer = setTimeout(() => reject(new Error("deadline")), 5000);'),
    ("tools/example_tests.py", 'with mock.patch.object(store.time, "sleep") as sleep:'),
    ("tools/example_tests.py", "retry(attempt, sleep=self.clock.sleep)"),
    ("tools/example_tests.py", "# time.sleep(1)"),
    ("tools/example_tests.py", "process.wait(timeout=30)"),
    ("tools/example_tests.sh", "# sleep 1"),
)


def _find(path, code):
    return [(wait.line, wait.kind) for wait in check.find_fixed_waits(path, "\n" + code + "\n")]


class FindFixedWaitsTest(unittest.TestCase):
    def test_finds_every_kind_of_fixed_wait(self):
        for path, code, kind in _FIXED_WAITS:
            with self.subTest(code=code):
                self.assertEqual([(2, kind)], _find(path, code))

    def test_every_rule_has_an_example(self):
        rules = {(path_suffixes, rule.name) for path_suffixes, rules in check._RULES
                 for rule in rules}
        examples = {(path_suffixes, kind) for path, _, kind in _FIXED_WAITS
                    for path_suffixes, _ in check._RULES if path.endswith(path_suffixes)}
        self.assertEqual(rules, examples)

    def test_accepts_waits_for_a_state(self):
        for path, code in _NO_FIXED_WAITS:
            with self.subTest(code=code):
                self.assertEqual([], _find(path, code))

    def test_a_comment_marker_in_a_literal_does_not_hide_code(self):
        for path, code in (
            (_TEST, 'open("https://example.test"); usleep(1);'),
            (_TEST, 'parse(R"(a " // b)"); usleep(1);'),
            ("donner/editor/wasm/tests/smoke.spec.ts",
             "await page.goto('https://example.test'); await page.waitForTimeout(1);"),
            ("donner/editor/wasm/tests/helper.mjs",
             "await page.goto(`http://localhost:${port}/`); await page.waitForTimeout(1);"),
        ):
            with self.subTest(code=code):
                self.assertEqual([(2, "sleep")], _find(path, code))

    def test_a_template_literal_of_several_lines_does_not_hide_code(self):
        code = "const page = `<a href=\n'http://localhost/'>\n\\`//`; setTimeout(resolve, 5);"
        self.assertEqual([(4, "sleep")], _find("donner/editor/wasm/tests/helper.mjs", code))
        # Elsewhere a backtick is no literal. Two of them in comments enclose no text.
        self.assertEqual([(3, "sleep")], _find(_TEST, "// a ` here\nusleep(1);  // usleep ` there"))

    def test_reads_test_sources_only(self):
        for path in (
            _TEST, "donner/base/tests/StallGuard.h", "donner/gpu/metal/tests/Surface_tests.mm",
            "donner/base/Parser_fuzzer.cc", "donner/editor/wasm/EditorSchedulerProbe.cc",
            "donner/svg/renderer/wasm/renderer-resources.spec.mjs", "examples/svg_viewer_test.mjs",
            "tools/fuzzing/tests/test_run.py", "build_defs/fuzzer_soak_tests.sh",
        ):
            with self.subTest(path=path):
                self.assertTrue(check.is_checked(path))
        for path in (
            "donner/editor/RenderWorker.cc", "tools/ci/gatekeeper.py", "tools/lint.sh",
            "donner/base/tests/README.md", "donner/editor/wasm/tests/responsiveness.perf.ts",
            "donner/editor/wasm/tests/frame-budget-harness.mjs",
            "third_party/library/tests/library_tests.cc", "donner/base/tests/testdata/script.py",
            "build_defs/check_fixed_waits_tests.py",
        ):
            with self.subTest(path=path):
                self.assertFalse(check.is_checked(path))


class TablesTest(unittest.TestCase):
    """Runs the check in a small repository with its own tables."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(directory.name)
        self._git("init", "-q", "-b", "main")
        self._git("config", "user.email", "tests@example.invalid")
        self._git("config", "user.name", "Test")

    def _git(self, *args):
        return subprocess.check_output(["git", *args], text=True).strip()

    def _write(self, files):
        for path, source in files.items():
            Path(path).parent.mkdir(parents=True, exist_ok=True)
            Path(path).write_text(source, encoding="utf-8")

    def _commit_base(self, files, backlog, allowed=None):
        """Commits `files` and a version of the check with these tables; returns the commit."""
        rows = "".join(f"    {path!r}: {number},\n" for path, number in backlog.items())
        self._write({**files, check._OWN_PATH: f"REASON = 'reason'\nALLOWED = {{{allowed or ''}}}\n"
                                               f"BACKLOG = {{\n{rows}}}\n"})
        self._git("add", ".")
        self._git("commit", "-q", "-m", "base")
        return self._git("rev-parse", "HEAD")

    def _check(self, base, backlog, allowed=None, options=()):
        """The exit status and the output of the check with these tables."""
        output = io.StringIO()
        with mock.patch.object(check, "BACKLOG", backlog), \
             mock.patch.object(check, "ALLOWED", allowed or {}), \
             contextlib.redirect_stdout(output):
            status = check.main(["--base-ref", base, *options])
        return status, output.getvalue()

    def _assert_fails(self, result, *messages):
        status, output = result
        self.assertEqual(1, status, output)
        for message in messages:
            self.assertIn(message, output)

    def _assert_passes(self, result, *messages):
        status, output = result
        self.assertEqual(0, status, output)
        for message in messages:
            self.assertIn(message, output)

    def test_counts_that_match_both_tables_pass(self):
        base = self._commit_base({_TEST: _SLEEP * 3, _OTHER: "int x;\n"}, {_TEST: 1},
                                 f"{_TEST!r}: (2, REASON)")
        status, output = self._check(base, {_TEST: 1}, {_TEST: (2, "Subject of the test.")})
        self.assertEqual((0, "OK: 2 test sources, 1 fixed waits in the backlog.\n"),
                         (status, output))

    def test_a_new_wait_fails_with_its_place_and_a_replacement(self):
        base = self._commit_base({_TEST: _SLEEP}, {_TEST: 1})
        self._write({_TEST: _SLEEP * 2, _OTHER: "\nusleep(1);\n"})
        self._assert_fails(
            self._check(base, {_TEST: 1}),
            f"{_TEST}: 2 fixed waits, but {check._OWN_PATH} allows 1\n",
            f"  {_TEST}:2: sleep: {_SLEEP}",
            f"{_OTHER}: 1 fixed wait, but {check._OWN_PATH} allows 0\n"
            f"  {_OTHER}:2: sleep: usleep(1);",
            "WaitUntil() or PollUntil() from donner/base/tests/StallGuard.h",
            "2 problem(s)",
        )

    def test_a_removed_wait_needs_a_lower_number(self):
        base = self._commit_base({_TEST: _SLEEP * 3}, {_TEST: 3})
        self._write({_TEST: _SLEEP})
        self._assert_fails(
            self._check(base, {_TEST: 3}),
            f"{_TEST}: 1 fixed wait, but {check._OWN_PATH} lists 3\n"
            "    Lower the number of this file in BACKLOG by 2",
        )
        self.assertEqual(0, self._check(base, {_TEST: 1})[0])

        self._assert_fails(self._check(base, {}, {_TEST: (2, "Subject of the test.")}),
                           "Lower the number of this file in ALLOWED by 1")

    def test_two_changes_that_remove_a_wait_each_do_not_turn_main_red(self):
        waits = [f"usleep({i});\n" + "int example;\n" * 8 for i in (1, 2, 3)]
        self._commit_base({_TEST: "".join(waits)}, {_TEST: 3})
        self._git("checkout", "-q", "-b", "second")
        self._commit_base({_TEST: "".join(waits[:2])}, {_TEST: 2})
        self._git("checkout", "-q", "main")
        first = self._commit_base({_TEST: "".join(waits[1:])}, {_TEST: 2})
        self._git("merge", "-q", "--no-edit", "second")
        self.assertEqual(waits[1], Path(_TEST).read_text(encoding="utf-8"))

        # The second pull request fails as long as it can still be changed.
        self._assert_fails(self._check(first, {_TEST: 2}),
                           f"{_TEST}: 1 fixed wait, but {check._OWN_PATH} lists 2")
        # On main, and for later changes, it is a note.
        note = (f"NOTE: {_TEST}: 1 fixed wait, but {check._OWN_PATH} lists 2\n"
                "    Lower the number of this file in BACKLOG by 1")
        merged = self._git("rev-parse", "HEAD")
        for result in (self._check(first, {_TEST: 2}, options=["--stale-is-note"]),
                       self._check(merged, {_TEST: 2})):
            self.assertEqual(0, result[0], result[1])
            self.assertIn(note, result[1])
        self.assertEqual(0, self._check(merged, {_TEST: 1})[0])

        # A new wait fits under the number, and still fails.
        self._write({_TEST: waits[1] + waits[2]})
        self._assert_fails(self._check(merged, {_TEST: 2}),
                           f"{_TEST}: 2 fixed waits, but 1 at {merged}\n"
                           f"  {_TEST}:1: sleep: usleep(2);")
        # Removing the last one leaves the number too high by more than before.
        self._write({_TEST: "int example;\n"})
        self._assert_fails(self._check(merged, {_TEST: 2}), "0 fixed waits, but")

    def test_a_wait_from_before_the_check_does_not_turn_main_red(self):
        self._write({_TEST: _SLEEP, _OTHER: "int x;\n"})
        self._git("add", ".")
        self._git("commit", "-q", "-m", "before the check")
        # 1. A change adds a wait. Its lint is green, because there is no check yet.
        self._git("checkout", "-q", "-b", "waits")
        self._write({_TEST: _SLEEP * 2})
        self._git("commit", "-q", "-a", "-m", "add a wait")
        # 2. The check lands, and the change merges without a new run.
        self._git("checkout", "-q", "main")
        check_landed = self._commit_base({}, {_TEST: 1})
        self._git("merge", "-q", "--no-edit", "waits")
        note = (f"NOTE: {_TEST}: 2 fixed waits, but {check._OWN_PATH} allows 1\n"
                f"  {_TEST}:1: sleep: {_SLEEP}  {_TEST}:2: sleep: {_SLEEP}")
        self._assert_passes(
            self._check(check_landed, {_TEST: 1}, options=["--stale-is-note"]), note,
            "Replace the wait that is too many. The number in BACKLOG may not grow.")

        # 3. Later changes that touch a test did nothing wrong.
        merged = self._git("rev-parse", "HEAD")
        self._write({_OTHER: "int y;\n"})
        self._assert_passes(self._check(merged, {_TEST: 1}), note)
        self._write({_TEST: "int y;\n" + _SLEEP * 2})
        self._assert_passes(self._check(merged, {_TEST: 1}), f"NOTE: {_TEST}: 2 fixed waits")
        self._write({_TEST: _SLEEP})
        self._assert_passes(self._check(merged, {_TEST: 1}), "OK: ")

        # A change that adds a wait to this file fails, also if it gives a reason for another one.
        self._write({_TEST: _SLEEP * 3})
        self._assert_fails(self._check(merged, {_TEST: 1}), f"{_TEST}: 3 fixed waits, but")
        self._assert_fails(self._check(merged, {}, {_TEST: (1, "Subject of the test.")}),
                           f"{_TEST}: 3 fixed waits, but")

    def test_an_older_change_that_adds_a_wait_fails_after_the_merge_with_main(self):
        self._write({_TEST: _SLEEP})
        self._git("add", ".")
        self._git("commit", "-q", "-m", "before the check")
        self._git("checkout", "-q", "-b", "older")
        self._write({_TEST: _SLEEP * 2, _OTHER: _SLEEP})
        self._git("add", ".")
        self._git("commit", "-q", "-m", "add waits")
        self._git("checkout", "-q", "main")
        main = self._commit_base({}, {_TEST: 1})
        self._git("checkout", "-q", "older")
        self._git("merge", "-q", "--no-edit", "main")
        self._assert_fails(self._check(main, {_TEST: 1}),
                           f"{_TEST}: 2 fixed waits, but {check._OWN_PATH} allows 1",
                           f"{_OTHER}: 1 fixed wait, but {check._OWN_PATH} allows 0",
                           "2 problem(s)")

    def test_a_wider_pattern_does_not_fail_for_waits_that_were_there(self):
        source = _SLEEP + "nap(5);\n"
        base = self._commit_base({_TEST: source, _OTHER: source}, {_TEST: 1, _OTHER: 1})
        suffixes, kinds = check._RULES[0]
        nap = check._Kind("nap", ("nap",), check.re.compile(r"\bnap\("), "Do not nap.")
        with mock.patch.object(check, "_RULES", ((suffixes, (*kinds, nap)),)):
            self._write({_TEST: "int x;\n" + source})
            self._assert_passes(self._check(base, {_TEST: 1, _OTHER: 1}),
                                f"NOTE: {_TEST}: 2 fixed waits", f"NOTE: {_OTHER}: 2 fixed waits")
            self._write({_TEST: source + "nap(6);\n"})
            self._assert_fails(self._check(base, {_TEST: 1, _OTHER: 1}),
                               f"{_TEST}: 3 fixed waits, but", "1 problem(s)")

    def test_a_number_that_got_too_low_fails(self):
        base = self._commit_base({_TEST: _SLEEP * 2}, {_TEST: 2})
        self._assert_fails(self._check(base, {_TEST: 1}),
                           f"{_TEST}: 2 fixed waits, but {check._OWN_PATH} allows 1")

    def test_a_listed_file_that_was_already_gone_is_a_note(self):
        before = self._commit_base({_TEST: _SLEEP, _OTHER: _SLEEP}, {_TEST: 1, _OTHER: 1})
        self._git("rm", "-q", _TEST)
        gone = f"{_TEST}: listed in {check._OWN_PATH}, but there is no such test source"
        self._assert_fails(self._check(before, {_TEST: 1, _OTHER: 1}), gone, "1 problem(s)")
        self._assert_passes(self._check(before, {_TEST: 1, _OTHER: 1},
                                        options=["--stale-is-note"]), "NOTE: " + gone)
        self._git("commit", "-q", "-m", "remove a test")
        self._assert_passes(self._check("HEAD", {_TEST: 1, _OTHER: 1}), "NOTE: " + gone)
        # An entry that is new since the base is a mistake of this change.
        self._assert_fails(self._check("HEAD", {_OTHER: 1}, {"gone_tests.py": (1, "A reason.")}),
                           "gone_tests.py: listed in")

    def test_a_new_wait_with_a_reason_passes(self):
        base = self._commit_base({_TEST: _SLEEP * 2}, {_TEST: 1}, f"{_TEST!r}: (1, REASON)")
        self._write({_TEST: _SLEEP * 3})
        status, output = self._check(base, {_TEST: 1}, {_TEST: (2, "Subject of the test.")})
        self.assertEqual(0, status, output)

    def test_the_backlog_cannot_grow(self):
        base = self._commit_base({_TEST: _SLEEP}, {_TEST: 1})
        self._write({_TEST: _SLEEP * 2})
        self._assert_fails(self._check(base, {_TEST: 2}),
                           f"{_TEST}: BACKLOG may only shrink, but this number grew from 1 to 2 "
                           f"since {base}.", "1 problem(s)")

    def test_the_backlog_gets_no_new_file(self):
        base = self._commit_base({_TEST: _SLEEP}, {_TEST: 1})
        self._write({_OTHER: _SLEEP})
        self._assert_fails(self._check(base, {_TEST: 1, _OTHER: 1}),
                           f"{_OTHER}: BACKLOG may only shrink, but this number grew from 0 to 1",
                           "1 problem(s)")

    def test_a_renamed_file_keeps_its_number(self):
        source = _SLEEP * 2 + "int example;\n" * 20
        base = self._commit_base({_TEST: source}, {_TEST: 2})
        self._git("mv", _TEST, _OTHER)
        self.assertEqual(0, self._check(base, {_OTHER: 2})[0])
        self._write({_OTHER: source + _SLEEP})
        self._assert_fails(self._check(base, {_OTHER: 3}), "grew from 2 to 3")

    def test_entries_need_a_file_a_number_and_a_reason(self):
        base = self._commit_base({_TEST: _SLEEP, _OTHER: "int x;\n"}, {_TEST: 1, _OTHER: 1})
        gone = "donner/base/tests/Gone_tests.cc"
        self._assert_fails(
            self._check(base, {_OTHER: 0}, {_TEST: (1, " "), gone: (1, "Subject of the test.")}),
            f"{_OTHER}: the number in {check._OWN_PATH} is 0; remove the entry",
            f"{_TEST}: the entry in ALLOWED needs a reason",
            f"{gone}: listed in {check._OWN_PATH}, but there is no such test source",
        )

    def test_a_base_that_cannot_be_read_is_an_error(self):
        base = self._commit_base({_TEST: _SLEEP}, {_TEST: 1})
        for missing in ("origin/main", "0" * 40, ""):
            with self.subTest(base=missing):
                with self.assertRaisesRegex(SystemExit, "^ERROR: cannot compare the backlog"):
                    self._check(missing, {_TEST: 1})
        for source in ("ALLOWED = {}\n", "BACKLOG = {}\n", "ALLOWED = {}\nBACKLOG = {\n",
                       "ALLOWED = {}\nBACKLOG = load()\n"):
            with self.subTest(source=source):
                self._write({check._OWN_PATH: source})
                self._git("commit", "-q", "-a", "-m", "no table")
                with self.assertRaisesRegex(SystemExit, "^ERROR: cannot compare .* cannot read"):
                    self._check("HEAD", {_TEST: 1})
        self.assertEqual(0, self._check(base, {_TEST: 1})[0])

        with contextlib.redirect_stderr(io.StringIO()) as errors, \
             self.assertRaises(SystemExit) as failed:
            check.main([])
        self.assertEqual(2, failed.exception.code)
        self.assertIn("--base-ref", errors.getvalue())

    def test_a_base_from_before_the_check_is_named(self):
        self._write({_TEST: _SLEEP})
        self._git("add", ".")
        self._git("commit", "-q", "-m", "base")
        empty_tree = self._git("hash-object", "-w", "-t", "tree", "/dev/null")
        for base in (self._git("rev-parse", "HEAD"), empty_tree):
            with self.subTest(base=base):
                status, output = self._check(base, {_TEST: 1})
                self.assertEqual(0, status, output)
                self.assertIn(f"NOTE: {base} has no {check._OWN_PATH}. The backlog was NOT "
                              "compared with an earlier one.\n", output)
                self._assert_fails(self._check(base, {}), f"NOTE: {base} has no")


if __name__ == "__main__":
    unittest.main()
