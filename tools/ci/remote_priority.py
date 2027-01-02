#!/usr/bin/env python3
"""Prints the remote-execution priority of a build: the older a build is, the sooner it runs.

Among builds that send equal priorities to the remote executor nothing says which one goes first, so
an old build can wait behind a younger one or share every scarce worker with it. With a priority
that falls with the start time, the oldest build gets a free worker first and younger builds fill
the rest, so no worker stays idle for the order.

The scheduler runs a higher number sooner, accepts 0 to 2147483647 and never stops a running
action (see "Remote-execution queue priority convention" in .bazelrc). The number is a band plus
the seconds that are left in it. Bands never overlap, so a higher one always goes first:

  LABELLED  a pull request with the label `ci:priority`;
  LIGHT     a run that the turnstile admitted as light: few targets, done in minutes;
  HEAVY     every other pull request run, and a large local build (`--local`);
  OTHER     a run without a pull request.

In CI the time is the pull request's `updated_at` in the event that started the run. A rerun
repeats that event, so it keeps its place.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import sys
from collections.abc import Mapping
from pathlib import Path

# Seconds in one band, almost 16 years from _START. Runs often start within the same minute, so the
# number counts seconds, and four bands of them must fit the scheduler's range.
BAND_SECONDS = 500_000_000
_START = datetime.datetime(2026, 1, 1, tzinfo=datetime.timezone.utc)
OTHER, HEAVY, LIGHT, LABELLED = range(4)
PRIORITY_LABEL = "ci:priority"


def priority(band: int, started: datetime.datetime) -> int:
    """The number for a build of `band` that started at `started`, which has a time zone."""
    seconds = int((started - _START).total_seconds())
    if not 0 <= seconds < BAND_SECONDS:
        raise ValueError(f"start time out of range: {started.isoformat()}")
    return (band + 1) * BAND_SECONDS - seconds


def run_priority(event: Mapping, run_class: str, now: datetime.datetime) -> int:
    """The number for the CI run that `event` started, admitted as `run_class`."""
    pull_request = event.get("pull_request")
    if not pull_request:
        return priority(OTHER, now)
    started = datetime.datetime.fromisoformat(pull_request["updated_at"].replace("Z", "+00:00"))
    if PRIORITY_LABEL in (label["name"] for label in pull_request["labels"]):
        return priority(LABELLED, started)
    return priority(LIGHT if run_class == "light" else HEAVY, started)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Prints the remote-execution priority of a build.")
    parser.add_argument("--local", action="store_true",
                        help="a large local build that starts now, in line with the heavy CI runs")
    now = datetime.datetime.now(datetime.timezone.utc)
    if parser.parse_args(argv).local:
        print(priority(HEAVY, now))
        return 0
    event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    print(run_priority(event, os.environ.get("RUN_CLASS", ""), now))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
