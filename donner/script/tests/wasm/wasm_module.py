"""Runs a WebAssembly module of this package under Node."""

import os
import shlex
import subprocess

from python.runfiles import runfiles


def _node_runfile(node_path):
    """Maps the toolchain's Node path, which is in an external repository, to its runfiles path."""
    prefix = "external/"
    if not node_path.startswith(prefix):
        raise ValueError("unexpected Node toolchain path: " + node_path)
    return node_path[len(prefix):]


def run(glue, node_options=(), args=()):
    """Runs the module of a JavaScript file.

    Returns the finished process and a text with everything it printed.
    """
    r = runfiles.Create()
    env = os.environ.copy()
    env["NODE_OPTIONS"] = shlex.join(
        option for option in shlex.split(env.get("NODE_OPTIONS", "")) if option != "--jitless")
    result = subprocess.run(
        [r.Rlocation(_node_runfile(os.environ["DONNER_NODE_PATH"])), *node_options,
         r.Rlocation(glue), *args],
        capture_output=True, env=env, text=True,
        timeout=max(10, int(os.environ.get("TEST_TIMEOUT", "300")) - 10))
    transcript = "exit {}\nSTDOUT:\n{}\nSTDERR:\n{}".format(
        result.returncode, result.stdout, result.stderr[-4000:])
    return result, transcript
