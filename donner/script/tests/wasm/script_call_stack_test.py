"""Runs scripts that call without end in WebAssembly, with as little stack as a browser has.

A browser has its own stack for calls, which the script engine cannot measure. The engine counts its
active calls instead (donner/script/QuickJsCallStack.h). If that does not stop a script in time, Node
throws a RangeError through the module, and this test names the script.
"""

import os
import re
import sys
import unittest

import wasm_module

# Chrome gives a worker 500 KB, and Node's own functions need some of it. The editor needs a part
# too before it runs a script, so scripts must get along with much less.
STACK_KIB = 330

STACK_ERROR = r"(?i)call stack size exceeded|stack overflow"
# The parser reaches the limit while it looks ahead, and then reports the next thing it misses.
OTHER_ERRORS = {"codeFunctions": "missing formal parameter"}


def _shard():
    """Tells Bazel that this test supports shards. Returns the number of this one and of all."""
    status_file = os.environ.get("TEST_SHARD_STATUS_FILE")
    if status_file:
        with open(status_file, "w", encoding="utf-8"):
            pass
    return os.environ.get("TEST_SHARD_INDEX", "0"), os.environ.get("TEST_TOTAL_SHARDS", "1")


class ScriptCallStackTest(unittest.TestCase):
    def test_every_script_ends_with_an_error_of_the_engine(self):
        glue = [path for path in sys.argv[1:] if path.endswith(".js")]
        self.assertEqual(len(glue), 1, sys.argv[1:])
        result, transcript = wasm_module.run(
            glue[0],
            # The second option selects the first compiler of V8. Its code needs the most stack for
            # a call.
            node_options=["--stack-size=%d" % STACK_KIB, "--liftoff-only"],
            args=_shard())
        cases = re.findall(r"^CASE (\w+) ms=(\d+) works=(\d) errors=(.*)$", result.stdout,
                           re.MULTILINE)
        self.assertTrue(cases, transcript)
        slowest = sorted(cases, key=lambda case: int(case[1]), reverse=True)[:3]
        print("Slowest scripts: " + ", ".join("%s %s ms" % case[:2] for case in slowest))
        self.assertRegex(result.stdout, r"(?m)^DONE %d$" % len(cases),
                         "The browser's stack overflowed after " + cases[-1][0] + "\n" + transcript)
        self.assertEqual(result.returncode, 0, transcript)
        for name, _, works, errors in cases:
            with self.subTest(script=name):
                self.assertEqual(works, "1", errors)
                self.assertRegex(errors, OTHER_ERRORS.get(name, STACK_ERROR))


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
