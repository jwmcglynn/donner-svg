"""Runs scripts that call without end in WebAssembly, with as little stack as a browser has.

A browser has its own stack for calls, which the script engine cannot measure. The engine counts its
active calls instead (donner/script/QuickJsCallStack.h). If that does not stop a script in time, Node
throws a RangeError through the module, and this test names the script.
"""

import os
import re
import shlex
import subprocess
import sys
import unittest

from python.runfiles import runfiles

# Chrome gives a worker 500 KB, and Node's own functions need some of it. The editor needs a part
# too before it runs a script, so scripts must get along with much less.
STACK_KIB = 330

STACK_ERROR = r"(?i)call stack size exceeded|stack overflow"
# The parser reaches the limit while it looks ahead, and then reports the next thing it misses.
OTHER_ERRORS = {"codeFunctions": "missing formal parameter"}


def _node_runfile(node_path):
    """Maps the toolchain's Node path, which is in an external repository, to its runfiles path."""
    prefix = "external/"
    if not node_path.startswith(prefix):
        raise ValueError("unexpected Node toolchain path: " + node_path)
    return node_path[len(prefix):]


class ScriptCallStackTest(unittest.TestCase):
    def test_every_script_ends_with_an_error_of_the_engine(self):
        r = runfiles.Create()
        glue = [path for path in sys.argv[1:] if path.endswith(".js")]
        self.assertEqual(len(glue), 1, sys.argv[1:])
        env = os.environ.copy()
        env["NODE_OPTIONS"] = shlex.join(
            option for option in shlex.split(env.get("NODE_OPTIONS", "")) if option != "--jitless")
        result = subprocess.run(
            [r.Rlocation(_node_runfile(os.environ["DONNER_NODE_PATH"])),
             "--stack-size=%d" % STACK_KIB,
             # The first compiler of V8. Its code needs the most stack for a call.
             "--liftoff-only",
             r.Rlocation(glue[0])],
            capture_output=True, env=env, text=True,
            timeout=max(10, int(os.environ.get("TEST_TIMEOUT", "300")) - 10))
        transcript = "exit {}\nSTDOUT:\n{}\nSTDERR:\n{}".format(
            result.returncode, result.stdout, result.stderr[-4000:])
        cases = re.findall(r"^CASE (\w+) works=(\d) errors=(.*)$", result.stdout, re.MULTILINE)
        self.assertTrue(cases, transcript)
        self.assertRegex(result.stdout, r"(?m)^DONE %d$" % len(cases),
                         "The browser's stack overflowed after " + cases[-1][0] + "\n" + transcript)
        self.assertEqual(result.returncode, 0, transcript)
        for name, works, errors in cases:
            with self.subTest(script=name):
                self.assertEqual(works, "1", errors)
                self.assertRegex(errors, OTHER_ERRORS.get(name, STACK_ERROR))


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
