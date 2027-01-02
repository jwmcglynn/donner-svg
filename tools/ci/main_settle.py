#!/usr/bin/env python3
"""Lets a run for a push to main wait for the pushes that follow it within two minutes.

Several pull requests are often merged right after each other. Without this wait, the run of the
first one starts at once and tests a commit that is no longer the newest one, and the run of the
newest commit waits until it ends.

  wait    The first step of each workflow in WORKFLOWS, for the first attempt of a push to main.
          Waits until the push is SETTLE_SECONDS old, and LISTING_SECONDS more. A run that waited
          behind another one is older than that and starts at once.
  cancel  The one step of main_settle.yml, which every push to main starts. Cancels the older runs
          that are still waiting when that push arrives. The concurrency group of each workflow
          then starts the run of the newest push, which waits in turn.

Both commands use the same rule, `superseded`. It looks only at the times at which GitHub created
the runs, so they agree without talking to each other. A series of pushes cannot hold main back for
longer than MAX_SERIES_SECONDS.

An older run is cancelled only if the newer push has an unfinished run of the same workflow, and
only until CANCEL_GRACE_SECONDS after its wait. A run that cannot read the list, or that nobody
cancels, waits until that time has passed and then tests its commit. So an error costs time, and no
run is cancelled after it has started its work.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import subprocess
import sys
import time
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass

# How long a push waits for the next one.
SETTLE_SECONDS = 120
# How long a new run may be missing from GitHub's list. A run decides this long after its wait, so it
# sees every push that came during the wait.
LISTING_SECONDS = 15
# After this time, the run of the newest push in a series starts without a wait.
MAX_SERIES_SECONDS = 600
# How long after its wait a superseded run can be cancelled. After that, it tests its commit.
CANCEL_GRACE_SECONDS = 180
POLL_SECONDS = 15

# The workflows whose pushes to main share one concurrency group.
# tools/ci_concurrency_policy_tests.py compares them with its own list.
WORKFLOWS = ("cmake.yml", "codeql.yml", "gcc_consumer.yml", "main.yml")


@dataclass(frozen=True)
class Run:
    """A first attempt of a workflow for a push to main."""

    id: int
    number: int
    created: float  # Epoch seconds.
    finished: bool


def parse_runs(listing: str) -> list[Run]:
    """Returns the first attempts in a `GET .../runs` response, newest first."""
    runs = [
        Run(id=run["id"], number=run["run_number"], finished=run["status"] == "completed",
            created=datetime.datetime.fromisoformat(
                run["created_at"].replace("Z", "+00:00")).timestamp())
        for run in json.loads(listing)["workflow_runs"] if run["run_attempt"] == 1
    ]
    return sorted(runs, key=lambda run: run.number, reverse=True)


def start_time(run: Run, runs: Sequence[Run]) -> float:
    """Returns when `run` stops waiting, if no newer push arrives before that."""
    series_start = run.created
    for older in sorted(runs, key=lambda other: other.number, reverse=True):
        if older.number >= run.number:
            continue
        if series_start - older.created >= SETTLE_SECONDS:
            break
        series_start = older.created
    return min(run.created + SETTLE_SECONDS,
               max(run.created, series_start + MAX_SERIES_SECONDS))


def superseded(run: Run, runs: Sequence[Run]) -> bool:
    """True if a newer push, whose run is not finished, arrived while `run` was waiting."""
    deadline = start_time(run, runs)
    return any(other.number > run.number and not other.finished and other.created < deadline
               for other in runs)


def _gh(*args: str) -> str | None:
    """Runs `gh api` and returns its output, or None when it fails."""
    result = subprocess.run(["gh", "api", *args], stdout=subprocess.PIPE, text=True, check=False)
    return result.stdout if result.returncode == 0 else None


def list_runs(repository: str, workflow: str,
              gh: Callable[..., str | None] = _gh) -> list[Run] | None:
    """Returns the newest runs of `workflow` for pushes to main, or None when GitHub fails."""
    listing = gh(f"repos/{repository}/actions/workflows/{workflow}/runs"
                 "?branch=main&event=push&per_page=50")
    try:
        return None if listing is None else parse_runs(listing)
    except (ValueError, KeyError, TypeError) as error:
        print(f"::warning::Cannot read the runs of {workflow}: {error!r}")
        return None


def wait(run_id: int, runs: Callable[[], list[Run] | None], clock: Callable[[], float] = time.time,
         sleep: Callable[[float], None] = time.sleep) -> None:
    """Returns when the run `run_id` should start its work."""
    # The push is not newer than this moment, so after this time `cancel` leaves the run alone.
    give_up = clock() + SETTLE_SECONDS + CANCEL_GRACE_SECONDS
    while clock() < give_up:
        known = runs()
        own = next((run for run in known or () if run.id == run_id), None)
        if known is None or own is None:
            print("This run is not in the list of runs yet.", flush=True)
            pause = POLL_SECONDS
        elif (remaining := start_time(own, known) + LISTING_SECONDS - clock()) > 0:
            print(f"Waiting {remaining:.0f} s for more merges.", flush=True)
            pause = min(remaining, POLL_SECONDS)
        elif superseded(own, known):
            print("A newer run waits. This one is about to be cancelled.", flush=True)
            pause = POLL_SECONDS
        else:
            print("No newer merge; starting.")
            return
        sleep(pause)
    print("::warning::GitHub did not answer, or did not cancel this run for a newer one; starting.")


def cancel(repository: str, gh: Callable[..., str | None] = _gh,
           clock: Callable[[], float] = time.time) -> None:
    """Cancels the runs that a newer push superseded while they waited."""
    for workflow in WORKFLOWS:
        runs = list_runs(repository, workflow, gh)
        for run in runs or ():
            if run.finished or not superseded(run, runs):
                continue
            if clock() >= start_time(run, runs) + CANCEL_GRACE_SECONDS:
                print(f"{workflow} run {run.number}: too late to cancel, it may have started")
                continue
            done = gh("--method", "POST", f"repos/{repository}/actions/runs/{run.id}/cancel")
            print(f"{workflow} run {run.number}: "
                  + ("cancelled, a newer push came" if done is not None else "cannot be cancelled"))


def main(argv: Sequence[str], environ: Mapping[str, str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("command", choices=("wait", "cancel"))
    command = parser.parse_args(argv).command
    repository = environ["GITHUB_REPOSITORY"]
    if command == "cancel":
        cancel(repository)
        return 0
    # owner/repository/.github/workflows/FILE@REF
    workflow = environ["GITHUB_WORKFLOW_REF"].split("@", 1)[0].rsplit("/", 1)[-1]
    wait(int(environ["GITHUB_RUN_ID"]), lambda: list_runs(repository, workflow))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], os.environ))
