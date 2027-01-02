"""Tests for trigger_fuzz.sh.

Tests the shell script's eligibility logic (rate limiting, commit checking,
locking) using subprocess calls with controlled state directories.
"""

import functools
import os
import shlex
import subprocess
import sys
import time
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).parent.parent))

from tests.tool_test_case import ToolTestCase

SCRIPT = Path(__file__).parent.parent / "trigger_fuzz.sh"


class TriggerTestCase(ToolTestCase):
    """Starts the trigger with --dry-run in a small repository of the test.

    `sleep` and `who` are fakes on PATH. So the CPU steal time is measured without a wait, and nobody
    else is logged in. How busy the host is only counts in TestQuietHours.
    """

    # A shell command that runs while the trigger measures how busy the host is.
    while_running = ""

    @functools.cached_property
    def repo(self) -> Path:
        """A clean checkout with one commit."""
        repo = self.tmp_path / "source"
        git = ["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid"]
        subprocess.run([*git, "init", "-q", "-b", "main", str(repo)], check=True)
        subprocess.run([*git, "-C", str(repo), "commit", "--allow-empty", "-qm", "Fixture"],
                       check=True)
        return repo

    def head(self) -> str:
        return subprocess.check_output(
            ["git", "-C", str(self.repo), "rev-parse", "HEAD"], text=True).strip()

    def last_run(self, seconds_ago: int, commit: str = "0" * 40) -> None:
        """Leaves the state of an earlier run."""
        (self.tmp_path / "last_run_timestamp").write_text(str(int(time.time()) - seconds_ago))
        (self.tmp_path / "last_run_commit").write_text(commit)

    def trigger(self, *arguments: str, **settings: str) -> str:
        """What the trigger prints in a dry run. Fails if it does not exit with 0."""
        tools = self.tmp_path / "bin"
        tools.mkdir(exist_ok=True)
        for name in ("sleep", "who"):
            (tools / name).write_text(f"#!/bin/sh\n{self.while_running}\n")
            (tools / name).chmod(0o755)
        result = subprocess.run(
            [str(SCRIPT), "--dry-run", *arguments],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=30,
            env={**os.environ, "PATH": f"{tools}:{os.environ['PATH']}",
                 "FUZZ_STATE_DIR": str(self.tmp_path), "FUZZ_REPO_DIR": str(self.repo),
                 "FUZZ_QUIET_MODE": "ignore", **settings},
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout


class TestHelp(TriggerTestCase):
    def test_help_names_every_setting(self):
        """The help is the whole comment at the top of the script, without its code."""
        output = self.trigger("--help")
        self.assertIn("Trigger script for continuous fuzzing of Donner.", output)
        self.assertIn("FUZZ_STEAL_THRESHOLD", output)
        self.assertNotIn("set -euo pipefail", output)
        self.assertNotIn("\n#", output)


class TestRateLimit(TriggerTestCase):
    def test_first_run_passes_rate_limit(self):
        """First run (no timestamp file) should pass rate limit check."""
        output = self.trigger()
        self.assertIn("Rate limit OK", output)
        self.assertIn("would start fuzzing now", output)

    def test_recent_run_is_rate_limited(self):
        """A run within the minimum interval should be rate limited."""
        self.last_run(seconds_ago=0)
        output = self.trigger()
        self.assertIn("Rate limited", output)
        self.assertNotIn("would start fuzzing", output)

    def test_old_run_passes_rate_limit(self):
        """A run older than the minimum interval should pass."""
        self.last_run(seconds_ago=8000)
        self.assertIn("would start fuzzing now", self.trigger())

    def test_custom_interval(self):
        """Custom FUZZ_MIN_INTERVAL should be respected."""
        self.last_run(seconds_ago=10)
        self.assertIn("would start fuzzing now", self.trigger(FUZZ_MIN_INTERVAL="5"))


class TestCommitCheck(TriggerTestCase):
    def test_no_previous_commit_is_first_run(self):
        """No commit file = first run, should pass."""
        self.assertIn("First run", self.trigger())

    def test_same_commit_skips(self):
        """Same commit as last run should skip."""
        self.last_run(seconds_ago=8000, commit=self.head())
        output = self.trigger()
        self.assertIn("No new commits", output)
        self.assertNotIn("would start fuzzing", output)

    def test_different_commit_proceeds(self):
        """Different commit should proceed."""
        self.last_run(seconds_ago=8000)
        output = self.trigger()
        self.assertIn("New commits", output)
        self.assertIn("would start fuzzing now", output)


class TestForceFlag(TriggerTestCase):
    def test_force_bypasses_rate_limit(self):
        """--force should bypass rate limiting and the commit check."""
        self.last_run(seconds_ago=0, commit=self.head())
        output = self.trigger("--force")
        self.assertIn("Rate limit bypassed", output)
        self.assertIn("Commit check bypassed", output)
        self.assertIn("would start fuzzing now", output)


class TestLocking(TriggerTestCase):
    def test_releases_the_lock(self):
        """Two runs in turn both get the lock."""
        for _ in range(2):
            self.assertIn("would start fuzzing now", self.trigger())

    def test_content_of_the_lock_file_does_not_matter(self):
        """Only the lock of the kernel counts, not a file that an earlier run left."""
        (self.tmp_path / "trigger.lock").write_text("999999999")
        self.assertIn("would start fuzzing now", self.trigger())


    def test_dashboard_shows_a_running_trigger(self):
        """The dashboard asks for the lock that the trigger holds."""
        seen = self.tmp_path / "seen"
        code = "import web_dashboard; print(web_dashboard.get_trigger_status()['is_running'])"
        self.while_running = (f"PYTHONPATH={shlex.quote(str(SCRIPT.parent))} "
                              f"{shlex.quote(sys.executable)} -c {shlex.quote(code)} "
                              f">{shlex.quote(str(seen))} 2>&1")
        output = self.trigger(FUZZ_QUIET_MODE="reduce", FUZZ_STEAL_THRESHOLD="101")
        self.assertIn("would start fuzzing now", output)
        self.assertEqual(seen.read_text(), "True\n")


class TestQuietHours(TriggerTestCase):
    # Steal time is a percentage, so a host is always busy at 0 and never at 101.

    def trigger_on_busy_host(self, mode: str = "reduce", **settings: str) -> str:
        return self.trigger(FUZZ_QUIET_MODE=mode, FUZZ_STEAL_THRESHOLD="0", **settings)

    def trigger_on_idle_host(self, **settings: str) -> str:
        return self.trigger(FUZZ_QUIET_MODE="reduce", FUZZ_STEAL_THRESHOLD="101", **settings)

    def test_ignore_mode_runs_full_speed(self):
        """FUZZ_QUIET_MODE=ignore should always run at full capacity."""
        output = self.trigger_on_busy_host("ignore")
        self.assertIn("Quiet hours: disabled", output)
        self.assertIn("would start fuzzing now", output)

    def test_no_contention_full_speed(self):
        """When no contention signals, run at full capacity."""
        output = self.trigger_on_idle_host()
        self.assertIn("host is idle", output)
        self.assertIn("would start fuzzing now", output)

    def test_steal_time_logged(self):
        """CPU steal time should be checked and logged."""
        self.assertRegex(self.trigger_on_idle_host(), r"CPU steal time \d+% \(threshold: 101%\)")

    def steal_time(self, user: int, steal: int, guest: int) -> str:
        """What the trigger logs if the host spends this time between its two samples."""
        tools = self.tmp_path / "bin"
        tools.mkdir(exist_ok=True)
        count = self.tmp_path / "samples"
        # cpu user nice system idle iowait irq softirq steal guest guest_nice
        (tools / "head").write_text(
            f"""#!/bin/sh
if [ -e '{count}' ]; then echo 'cpu {100 + user} 0 0 100 0 0 0 {100 + steal} {100 + guest} 0'
else echo 'cpu 100 0 0 100 0 0 0 100 100 0'; touch '{count}'; fi
""")
        (tools / "head").chmod(0o755)
        return self.trigger_on_idle_host()

    def test_steal_time_is_the_share_of_the_hypervisor(self):
        """A quarter of the time was stolen. Guest time is a part of the user time."""
        self.assertIn("CPU steal time 25% ", self.steal_time(user=75, steal=25, guest=50))

    def test_guest_time_is_no_steal_time(self):
        """The virtual machines of this host do not steal time from it."""
        self.assertIn("CPU steal time 0% ", self.steal_time(user=100, steal=0, guest=100))

    def test_high_steal_triggers_quiet(self):
        """Steal threshold of 0% should always trigger quiet mode."""
        output = self.trigger_on_busy_host()
        self.assertRegex(output, r"CPU steal time \(\d+%\) >= threshold \(0%\)")
        self.assertIn("quiet mode", output)

    def test_load_threshold_below(self):
        """Load below threshold should not trigger quiet mode."""
        output = self.trigger_on_idle_host(FUZZ_LOAD_THRESHOLD="999999")
        self.assertIn("host is idle", output)
        self.assertIn("would start fuzzing now", output)

    def test_skip_mode_exits_when_busy(self):
        """FUZZ_QUIET_MODE=skip should exit when contention is detected."""
        output = self.trigger_on_busy_host("skip")
        self.assertIn("skipping fuzzing", output)
        self.assertNotIn("would start fuzzing", output)

    def test_reduce_mode_shows_reduced_workers(self):
        """FUZZ_QUIET_MODE=reduce should log the reduced worker count."""
        output = self.trigger_on_busy_host(FUZZ_QUIET_WORKERS="3")
        self.assertIn("reducing to 3 workers", output)

    def test_quiet_dry_run_message(self):
        """Dry run in quiet mode should mention quiet mode."""
        self.assertIn("would start fuzzing in quiet mode (2 workers)", self.trigger_on_busy_host())


class TestDryRun(TriggerTestCase):
    def test_dry_run_does_not_modify_state(self):
        """--dry-run should not create timestamp or commit files."""
        self.trigger()
        self.assertFalse((self.tmp_path / "last_run_timestamp").exists())
        self.assertFalse((self.tmp_path / "last_run_commit").exists())

    def test_dry_run_message(self):
        self.assertIn("Dry run: would start fuzzing now", self.trigger())


if __name__ == "__main__":
    unittest.main()
