"""Runs scripts that call without end in WebAssembly, with much less stack than browsers have.

A browser has its own stack for calls, which the script engine cannot measure. The engine counts its
active calls instead (donner/script/QuickJsCallStack.h). If that does not stop a script in time, Node
throws a RangeError through the module, and this test names the script.
"""

import os
import re
import sys
import unittest

import wasm_module

# Browsers give more, but they can also need more for each call than Node. This is enough for the values
# in QuickJsCallStack.cc, and too little if a function of the engine counts for much less.
STACK_KIB = 160
# Enough for scripts with twice the normal limit.
LARGE_STACK_KIB = 900

# How deep scripts can go with the normal limit, a little less than calculated: calls of a simple
# function, nested JSON, parentheses and function expressions that are called at once, a function that
# getAttribute() calls, and events that send events. The values are provisional, until the limit is
# based on measured depths.
MINIMUM_DEPTH = {
    "function": 76,
    "json": 112,
    "parentheses": 11,
    "functions": 5,
    "attribute": 4,
    "events": 5,
}
# Scripts would get deeper than this if something did not count for enough. For a simple function, that
# is the engine's JS_CallInternal, for example because the compiler put a copy of it into its caller.
# For the other two, it is the call into Donner.
MAXIMUM_DEPTH = {
    "function": 90,
    "attribute": 9,
    "events": 12,
}

STACK_ERROR = r"(?i)call stack size exceeded|stack overflow"
# The parser looks ahead at a bracket. If it reaches the limit there, it drops that error, goes on, and
# can report a syntax error at the bracket instead. The script ends in both cases. Which of the two
# errors it gets depends on how much of the stack is in use where the parser starts.
OTHER_ERRORS = {
    "codeFunctions": "missing formal parameter",
    "codeObjects": "invalid property name",
}


def _shard():
    """Tells Bazel that this test supports shards. Returns the number of this one and of all."""
    status_file = os.environ.get("TEST_SHARD_STATUS_FILE")
    if status_file:
        with open(status_file, "w", encoding="utf-8"):
            pass
    return os.environ.get("TEST_SHARD_INDEX", "0"), os.environ.get("TEST_TOTAL_SHARDS", "1")


def _depths(output):
    """Returns the depth for each way to call or nest."""
    line = re.search(r"^DEPTH (.*)$", output, re.MULTILINE)
    return {name: int(value) for name, value in re.findall(r"(\w+)=(\d+)", line.group(1))}


class ScriptCallStackTest(unittest.TestCase):
    def _run(self, stack_kib, args):
        glue = [path for path in sys.argv[1:] if path.endswith(".js")]
        self.assertEqual(len(glue), 1, sys.argv[1:])
        return wasm_module.run(
            glue[0],
            # The second option selects the first compiler of V8. Its code needs the most stack for
            # a call.
            node_options=["--stack-size=%d" % stack_kib, "--liftoff-only"],
            args=args)

    def test_twice_the_limit_doubles_the_depth(self):
        # Without enough stack in linear memory, the engine would silently use a lower limit.
        result, transcript = self._run(LARGE_STACK_KIB, ("0", "1", "1", "depth"))
        self.assertEqual(result.returncode, 0, transcript)
        normal = _depths(result.stdout)
        result, transcript = self._run(LARGE_STACK_KIB, ("0", "1", "2", "depth"))
        self.assertEqual(result.returncode, 0, transcript)
        double = _depths(result.stdout)
        print("Depths: %s, with twice the limit: %s" % (normal, double))
        for name, maximum in MAXIMUM_DEPTH.items():
            with self.subTest(depth=name):
                self.assertLessEqual(normal[name], maximum, normal)
        self.assertAlmostEqual(double["function"] / normal["function"], 2, delta=0.1)

    def test_calls_into_donner_count_only_until_they_end(self):
        result, transcript = self._run(LARGE_STACK_KIB, ("0", "1", "1", "repeat"))
        self.assertEqual(result.returncode, 0, transcript)
        repeats = re.findall(r"^REPEAT counted=(-?\d+) depths=(\S*)$", result.stdout, re.MULTILINE)
        self.assertEqual([counted for counted, _ in repeats], ["0"] * 4, transcript)
        first, no_time, no_memory, last = (depths for _, depths in repeats)
        # The same errors at the same depths each time: for events, and for a name of an attribute.
        self.assertRegex(first, r"^RangeError:(\d+),RangeError:(\d+)"
                         r"(,RangeError:\1,RangeError:\2){2}$")
        self.assertEqual((no_time, no_memory), ("", ""))
        self.assertEqual(last, first)

    def test_every_script_ends_with_an_error_of_the_engine(self):
        result, transcript = self._run(STACK_KIB, _shard())
        cases = re.findall(r"^CASE (\w+) ms=(\d+) works=(\d) errors=(.*)$", result.stdout,
                           re.MULTILINE)
        started = re.findall(r"^RUN (\w+)$", result.stdout, re.MULTILINE)
        self.assertTrue(started,
                        "No script ran, so this is not an overflow in the engine. Node itself may not "
                        "start with %d KiB of stack.\n%s" % (STACK_KIB, transcript))
        slowest = sorted(cases, key=lambda case: int(case[1]), reverse=True)[:3]
        print("Slowest scripts: " + ", ".join("%s %s ms" % case[:2] for case in slowest))
        self.assertRegex(result.stdout, r"(?m)^DONE %d$" % len(cases),
                         "The browser's stack overflowed in " + started[-1] + "\n" + transcript)
        self.assertEqual(result.returncode, 0, transcript)
        depths = _depths(result.stdout)
        for name, minimum in MINIMUM_DEPTH.items():
            with self.subTest(depth=name):
                self.assertGreaterEqual(depths.get(name, 0), minimum, depths)
        for name, _, works, errors in cases:
            with self.subTest(script=name):
                self.assertEqual(works, "1", errors)
                other = "|" + OTHER_ERRORS[name] if name in OTHER_ERRORS else ""
                self.assertRegex(errors, STACK_ERROR + other)


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
