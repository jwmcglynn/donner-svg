"""Tests that the parts of the GitHub-hosted nightly build cover every target."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from python.runfiles import runfiles
from tools import test_timing
from tools.test_executable_fixtures import ExecutableFixtureDirectory

GOLD = "--linkopt=-fuse-ld=gold"
PARTS = ("sanitizers", "web", "editor", "core")


class HostedNightlyBuildTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        files = runfiles.Create()
        cls.script = files.Rlocation("donner/tools/ci/hosted_nightly_build.sh")
        cls.variants = Path(
            files.Rlocation("donner/build_defs/sanitizer_variants.bzl")).read_text(encoding="utf-8")
        cls.workflow = Path(files.Rlocation(
            "donner/.github/workflows/github_hosted_nightly.yml")).read_text(encoding="utf-8")
        cls.executables = ExecutableFixtureDirectory()
        cls.addClassCleanup(cls.executables.cleanup)
        # Records its arguments, and fails when it runs for the FAIL_AT-th time.
        cls.executables.write("bazelisk", """#!/bin/sh
echo "$*" >> "$LOG"
[ "$(wc -l < "$LOG")" -ne "$FAIL_AT" ]
""")

    def _run(self, *args, fail_at=0):
        """(exit code, arguments of each Bazel command) of the script."""
        with tempfile.TemporaryDirectory() as root:
            log = Path(root, "log")
            log.touch()
            result = subprocess.run(
                ["bash", self.script, *args], capture_output=True, text=True, check=False,
                timeout=test_timing.STALL_GUARD_SECONDS,
                env={**os.environ, "LOG": str(log), "FAIL_AT": str(fail_at),
                     "PATH": "%s:%s" % (self.executables.path, os.environ["PATH"])})
            return result.returncode, [line.split() for line in
                                       log.read_text(encoding="utf-8").splitlines()]

    @staticmethod
    def _selection(command):
        """(tags kept, tags left out, patterns built, patterns left out) of a Bazel command."""
        at = command.index("--")
        tags = [tag for flag in command[:at] if flag.startswith("--build_tag_filters=")
                for tag in flag.split("=", 1)[1].split(",")]
        patterns = command[at + 1:]
        return ({tag for tag in tags if tag[0] != "-"}, {tag[1:] for tag in tags if tag[0] == "-"},
                {p for p in patterns if p[0] != "-"}, {p[1:] for p in patterns if p[0] == "-"})

    def test_what_the_core_part_leaves_out_the_other_parts_build(self):
        first = {}
        for part in PARTS:
            code, commands = self._run(part)
            self.assertEqual(0, code)
            first[part] = self._selection(commands[0])
        kept, tags, built, packages = first["core"]
        self.assertEqual((set(), {"//..."}), (kept, built))
        self.assertEqual((tags, set(), {"//..."}, set()), first["sanitizers"])
        web, editor = first["web"], first["editor"]
        self.assertEqual((set(), tags, set()), (web[0], web[1], web[3]))
        # What the editor part leaves out of its packages, the web part builds.
        self.assertEqual((set(), tags, web[2]), (editor[0], editor[1], editor[3]))
        self.assertEqual(packages, editor[2] | web[2])
        self.assertTrue(tags and editor[2] and web[2])

    def test_every_part_builds_the_same_targets_again_with_gold(self):
        for part in PARTS:
            with self.subTest(part=part):
                _, commands = self._run(part)
                self.assertEqual([False, True], [GOLD in command for command in commands])
                default, gold = map(self._selection, commands)
                self.assertEqual(default, gold)

    def test_every_build_has_the_nightly_options_and_no_others(self):
        # The workflow configures the remote cache, so no option here may change it.
        for part in PARTS:
            for command in self._run(part)[1]:
                self.assertEqual(["build", "--config=ci", "--//build_defs/pch:mode=off"],
                                 command[:3])
                others = [arg for arg in command[3:command.index("--")] if arg != GOLD]
                self.assertEqual([], [arg for arg in others
                                      if not arg.startswith("--build_tag_filters=")])

    def test_every_sanitizer_variant_is_in_the_sanitizers_part(self):
        table = self.variants.split("SANITIZER_VARIANTS = {", 1)[1].split("\n}\n", 1)[0]
        names = set(re.findall(r'^    "(\w+)": struct\(', table, re.MULTILINE))
        self.assertTrue(names)
        self.assertEqual({"sanitizer_" + name for name in names},
                         self._selection(self._run("sanitizers")[1][0])[0])

    def test_a_failed_build_fails_the_part_after_the_other_build(self):
        for part in PARTS:
            for fail_at in (1, 2):
                with self.subTest(part=part, fail_at=fail_at):
                    code, commands = self._run(part, fail_at=fail_at)
                    self.assertNotEqual(0, code)
                    self.assertEqual(2, len(commands))

    def test_the_workflow_runs_every_part(self):
        # Exact text, so that no part can be excluded, skipped, or stopped by another one's failure.
        strategy = self.workflow.split("    strategy:\n", 1)[1].split("    steps:\n", 1)[0]
        self.assertEqual(
            ["      fail-fast: false", "      matrix:", "        part:"] +
            ["          - " + part for part in PARTS],
            [line for line in strategy.splitlines() if not line.lstrip().startswith("#")])
        self.assertEqual("""
        run: tools/ci/hosted_nightly_build.sh ${{ matrix.part }}
""", self.workflow.split("      - name: Build this part of //...", 1)[1])

    def test_an_unknown_part_is_refused(self):
        self.assertEqual((2, []), self._run("everything"))
        self.assertEqual((2, []), self._run())


if __name__ == "__main__":
    unittest.main()
