"""Runs the limit for short Bazel commands against real child processes.

The hung cases do not depend on how fast a host starts processes: the stand-in server reports
itself ready before the limited command starts, and a command that hangs never ends on its own
while the test runs.
"""

import contextlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest

from python.runfiles import runfiles
from tools import test_timing

SCRIPT = runfiles.Create().Rlocation("donner/tools/ci/bazel_stall_dump.py")

# A stand-in for a Bazel server: it answers SIGQUIT in its jvm.out like a Java process and goes on.
SERVER = textwrap.dedent("""\
    import pathlib, signal, sys
    base = pathlib.Path(sys.argv[1].split("=", 1)[1])
    def dump(*_):
        with open(base / "server" / "jvm.out", "a") as log:
            log.write('Full thread dump\\n"skyframe-evaluator" waiting\\nJNI global refs: 1\\n')
    signal.signal(signal.SIGQUIT, dump)
    print("ready", flush=True)
    while True:
        signal.pause()
    """)
# A command that starts a child which holds standard output open, like bazelisk and its client.
HUNG = ("import signal, subprocess, sys; "
        "subprocess.Popen([sys.executable, '-c', 'import signal; signal.pause()']); "
        "signal.pause()")


def limited(workspace, limit, *command):
    """Runs the script; standard output is a pipe that ends only once every writer has exited."""
    return subprocess.run(
        [sys.executable, SCRIPT, "--limit-seconds", str(limit), "--", *command], cwd=workspace,
        capture_output=True, text=True, timeout=test_timing.STALL_GUARD_SECONDS, check=False)


@contextlib.contextmanager
def stand_in_server(workspace, output_base):
    (output_base / "server").mkdir(parents=True)
    (output_base / "server" / "jvm.out").write_text("an older line\n")
    with subprocess.Popen(
            [sys.executable, "-c", SERVER, "--output_base=%s" % output_base,
             "--workspace_directory=%s" % workspace], stdout=subprocess.PIPE, text=True) as server:
        try:
            if server.stdout.readline() != "ready\n":
                raise AssertionError("the stand-in server did not start")
            yield server
        finally:
            server.kill()


class BazelStallDumpTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.workspace = self.root / "workspace"
        self.workspace.mkdir()

    def test_passes_output_and_status_on(self):
        for status in (0, 7):
            with self.subTest(status=status):
                result = limited(
                    self.workspace, 4 * test_timing.STALL_GUARD_SECONDS, sys.executable, "-c",
                    "import sys; print('//a:b'); sys.exit(%d)" % status)
                self.assertEqual((status, "//a:b\n", ""),
                                 (result.returncode, result.stdout, result.stderr))

    def test_reports_a_command_ended_by_a_signal(self):
        result = limited(self.workspace, 4 * test_timing.STALL_GUARD_SECONDS, sys.executable, "-c",
                         "import os, signal; os.kill(os.getpid(), signal.SIGKILL)")
        self.assertEqual(128 + 9, result.returncode, result.stderr)

    def test_hang_prints_the_thread_dump_of_this_workspace_and_fails(self):
        other = self.root / "other"
        other.mkdir()
        with stand_in_server(self.workspace, self.root / "base") as server, \
                stand_in_server(other, self.root / "other_base"):
            result = limited(self.workspace, 0.1, sys.executable, "-c", HUNG)
            self.assertEqual(124, result.returncode, result.stderr)
            self.assertIn("::error::No result after 0.1 s", result.stderr)
            self.assertEqual(1, result.stderr.count('"skyframe-evaluator" waiting'), result.stderr)
            self.assertNotIn("an older line", result.stderr)
            self.assertIsNone(server.poll(), "the report must not end the server")
        self.assertEqual("an older line\n",
                         (self.root / "other_base" / "server" / "jvm.out").read_text())

    def test_hang_without_a_server_says_so_and_fails(self):
        result = limited(self.workspace, 0.1, sys.executable, "-c", HUNG)
        self.assertEqual(124, result.returncode, result.stderr)
        self.assertIn("No Bazel server of this workspace is running.", result.stderr)


if __name__ == "__main__":
    unittest.main()
