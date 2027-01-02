"""Base class for the tests of the fuzzing tools."""

import contextlib
import functools
import io
import os
from pathlib import Path
import shlex
import tempfile
import unittest
from unittest import mock


# Where the commands of the host are. Not every host has them in /usr/bin and /bin.
HOST_PATH = os.environ.get("PATH", os.defpath)

# The first lines of a fake fuzzer. The tools start it with a fixed PATH, as a real one, which needs
# no commands.
FAKE_FUZZER_START = f"#!/bin/bash\nPATH={shlex.quote(HOST_PATH)}\n"


class CapturedOutput:
    """What a test has printed so far."""

    def __init__(self):
        self.stdout = io.StringIO()
        self.stderr = io.StringIO()

    @property
    def out(self) -> str:
        return self.stdout.getvalue()

    @property
    def err(self) -> str:
        return self.stderr.getvalue()


class ToolTestCase(unittest.TestCase):
    """A test with a directory of its own. Everything it replaces is restored at its end."""

    @functools.cached_property
    def tmp_path(self) -> Path:
        """An empty directory that is removed after the test."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        return Path(directory.name)

    def replace(self, target: str, value) -> None:
        """Sets the module attribute `target`, for example "dashboard.RUNS_DIR", to `value`."""
        patcher = mock.patch(target, value)
        patcher.start()
        self.addCleanup(patcher.stop)

    def capture_output(self) -> CapturedOutput:
        """Captures everything that the test prints from now on."""
        captured = CapturedOutput()
        for redirect in (
            contextlib.redirect_stdout(captured.stdout),
            contextlib.redirect_stderr(captured.stderr),
        ):
            redirect.__enter__()
            self.addCleanup(redirect.__exit__, None, None, None)
        return captured
