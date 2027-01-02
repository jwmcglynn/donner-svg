#!/usr/bin/env python3
"""Runs one short Bazel command under a time limit, and shows where the server stands on a hang.

    bazel_stall_dump.py --limit-seconds N -- COMMAND [ARG...]

Run it from the workspace root. The command keeps this process's standard streams, so it can be
used inside a pipeline or a command substitution. Its exit status is passed on (128 + N for a
command ended by signal N).

A command that still runs after N seconds is a hang: this prints the process state and a thread
dump of the workspace's Bazel server to standard error, stops the command and every process it
started in its process group, and exits 124. It never runs the command a second time. Use it for a
command that normally ends in a small part of the limit; tools/ci/bazel_watchdog.sh follows the
progress of a long build instead.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

STALL_EXIT_CODE = 124
# A Java server answers SIGQUIT with a thread dump in its server/jvm.out and goes on running.
DUMP_LIMIT_SECONDS = 30
# The last line of the thread part of a dump, after every stack.
DUMP_END = "JNI global ref"
# Time a stopped command gets to exit after SIGTERM.
STOP_LIMIT_SECONDS = 15


def _log(text: str) -> None:
    print(text, file=sys.stderr, flush=True)


def find_servers(process_table: str, workspace: Path) -> list[tuple[int, Path]]:
    """Returns the process ID and output base of each Bazel server of `workspace`.

    Args:
      process_table: Output of `ps -o pid=,args=`.
      workspace: The workspace root.
    """
    servers = []
    for line in process_table.splitlines():
        pid, *arguments = line.split()
        options = dict(a.split("=", 1) for a in arguments if a.startswith("--") and "=" in a)
        directory, base = options.get("--workspace_directory"), options.get("--output_base")
        if directory and base and os.path.realpath(directory) == os.path.realpath(workspace):
            servers.append((int(pid), Path(base)))
    return servers


def dump_server(pid: int, output_base: Path) -> str:
    """Asks a Bazel server for a thread dump and returns what it wrote, or why there is none."""
    log = output_base / "server" / "jvm.out"
    try:
        start = log.stat().st_size
        os.kill(pid, signal.SIGQUIT)
        deadline = time.monotonic() + DUMP_LIMIT_SECONDS
        while True:
            with log.open("rb") as file:
                file.seek(start)
                text = file.read().decode(errors="replace")
            if DUMP_END in text:
                return text
            if time.monotonic() > deadline:
                return "%s\nNo complete thread dump after %d s." % (text, DUMP_LIMIT_SECONDS)
            time.sleep(0.2)
    except OSError as error:
        return "No thread dump: %s" % error


def report_servers(workspace: Path) -> None:
    """Prints the process state and a thread dump of each Bazel server of `workspace`."""
    table = subprocess.run(["ps", "-A", "-ww", "-o", "pid=,args="], capture_output=True, text=True,
                           errors="replace", check=False, timeout=DUMP_LIMIT_SECONDS).stdout
    servers = find_servers(table, workspace)
    if not servers:
        _log("No Bazel server of this workspace is running.")
    for pid, output_base in servers:
        state = subprocess.run(["ps", "-o", "pid,stat,time,etime", "-p", str(pid)],
                               capture_output=True, text=True, check=False,
                               timeout=DUMP_LIMIT_SECONDS).stdout
        _log("Bazel server:\n%s%s" % (state, dump_server(pid, output_base)))


def _stop(process: subprocess.Popen) -> None:
    for signal_number in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(process.pid, signal_number)
            process.wait(STOP_LIMIT_SECONDS)
        except (ProcessLookupError, PermissionError, subprocess.TimeoutExpired):
            # macOS reports a group of which only ended processes are left as EPERM.
            pass


def run(command: list[str], limit_seconds: float) -> int:
    """Runs `command` and returns its exit status, or 124 after reporting and stopping a hang."""
    process = subprocess.Popen(command, start_new_session=True)
    try:
        status = process.wait(limit_seconds)
        return status if status >= 0 else 128 - status
    except subprocess.TimeoutExpired:
        _log("::error::No result after %g s: %s" % (limit_seconds, " ".join(command[:2])))
        try:
            report_servers(Path.cwd())
        except (OSError, subprocess.SubprocessError) as error:
            _log("No report on the Bazel server: %s" % error)
        return STALL_EXIT_CODE
    finally:
        # Also on an interrupt of this process, which the command's own session does not receive.
        if process.returncode is None:
            _stop(process)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--limit-seconds", type=float, required=True)
    parser.add_argument("command", nargs="+")
    arguments = parser.parse_args(argv)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(128 + signal.SIGTERM))
    return run(arguments.command, arguments.limit_seconds)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
