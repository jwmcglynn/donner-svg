"""Runs scripts that call without end in WebAssembly, with much less stack than browsers have.

A browser has its own stack for calls, which the script engine cannot measure. The engine counts its
active calls instead (donner/script/QuickJsCallStack.h). If that does not stop a script in time, Node
throws a RangeError through the module, and this test names the script.
"""

import collections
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
# Enough for scripts with four times the normal limit.
VERY_LARGE_STACK_KIB = 1800

# How deep scripts can go with the normal limit: calls of a simple function, nested JSON, parentheses
# and function expressions that are called at once, a function that getAttribute() calls, one that
# setting a style property calls, one that setPathData() calls for a number, events that send events,
# and listeners that move the focus when it is taken away. The optimized module that this test runs
# reached 75, 108, 50, 14, 5, 4, 5, 5 and 5 with Emscripten 5.0.5 and QuickJS-ng 0.19.0. Most minimums
# are a little lower. Those of the setter, the events and blur are not, but by calculation, another
# function of the engine in each of their levels still fits.
MINIMUM_DEPTH = {
    "function": 73,
    "json": 105,
    "parentheses": 48,
    "functions": 13,
    "attribute": 4,
    "setter": 4,
    "pathData": 4,
    "events": 5,
    "blur": 5,
}
# Scripts would get deeper than this if something did not count for enough. For a simple function, that
# is the engine's JS_CallInternal, for example because the compiler put a copy of it into its caller.
# For nested code, it is a compiler that puts more functions of the parser into their callers. Those
# then need more stack for each call, so calculate the values in QuickJsCallStack.cc again. For
# everything else, it is the call into Donner. Scripts get deeper than a maximum only if those
# values are so small that twice the limit no longer fits into the stack of browsers. For the
# setter, pathData, the events and blur, one more level can almost fit, so a small change of the
# compiler can allow it. Their maximum is therefore one higher than the depth that was measured.
MAXIMUM_DEPTH = {
    "function": 80,
    "parentheses": 55,
    "functions": 16,
    "attribute": 5,
    "setter": 5,
    "pathData": 6,
    "events": 6,
    "blur": 6,
}

# The most functions of the engine that are active for each level of nested code, without those that
# the compiler puts into their callers. It gives no warning if it does not do that, for example for a
# function that calls itself. Then scripts can nest less deep.
MAXIMUM_FUNCTIONS_PER_LEVEL = {"parentheses": 2, "functions": 7}

# The most stack that browsers may need for each byte that the engine counts. With more, twice the
# normal limit would not fit into the smallest stack that a worker gets.
MAXIMUM_STACK_FOR_COUNTED_BYTE = 1.125
# The calculation of the values in QuickJsCallStack.cc assumes that browsers can need twice as much
# stack for a function as Node, and this much more.
MORE_BYTES_FOR_FUNCTION = 624
# Two stacks for Node, too small for 32 times the normal limit. Node needs less stack for each call on
# x86-64 than on Arm, so the larger one uses only about half of that limit on Arm.
SMALLER_STACK_KIB = 200
LARGER_STACK_KIB = 400

STACK_ERROR = r"(?i)call stack size exceeded|stack overflow"
# The report for a thrown object that is not an Error, if too little stack is left to call its
# toString().
NO_TEXT = "Unknown error"


def _shard():
    """Tells Bazel that this test supports shards. Returns the number of this one and of all."""
    status_file = os.environ.get("TEST_SHARD_STATUS_FILE")
    if status_file:
        with open(status_file, "w", encoding="utf-8"):
            pass
    return os.environ.get("TEST_SHARD_INDEX", "0"), os.environ.get("TEST_TOTAL_SHARDS", "1")


def _runs_in_shard(number):
    """Returns whether this shard runs a test that only one of them has to run."""
    shard, shards = (int(value) for value in _shard())
    return shard == number % shards


def _depths(output):
    """Returns the depth for each way to call or nest."""
    line = re.search(r"^DEPTH (.*)$", output, re.MULTILINE)
    return {name: int(value) for name, value in re.findall(r"(\w+)=(\d+)", line.group(1))}


class ScriptCallStackTest(unittest.TestCase):
    def _run(self, stack_kib, args, node_options=()):
        glue = [path for path in sys.argv[1:] if path.endswith(".js")]
        self.assertEqual(len(glue), 1, sys.argv[1:])
        return wasm_module.run(
            glue[0],
            # The second option selects the first compiler of V8. Its code needs the most stack for
            # a call.
            node_options=["--stack-size=%d" % stack_kib, "--liftoff-only", *node_options],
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
        # A little more than twice, because what is active before the first call counts only once.
        self.assertAlmostEqual(double["function"] / normal["function"], 2, delta=0.15)

    def test_nested_code_needs_few_functions_of_the_engine(self):
        depths = []
        for factor in ("1", "4"):
            result, transcript = self._run(VERY_LARGE_STACK_KIB, ("0", "1", factor, "depth"))
            self.assertEqual(result.returncode, 0, transcript)
            depths.append(_depths(result.stdout))
        # The difference leaves out what is active before the nested code starts.
        levels = {name: depths[1][name] - depths[0][name] for name in depths[0]}
        # Each level of nested JSON is one function.
        functions = {name: levels["json"] / levels[name] for name in MAXIMUM_FUNCTIONS_PER_LEVEL}
        print("Functions per level: %s" % functions)
        for name, maximum in MAXIMUM_FUNCTIONS_PER_LEVEL.items():
            with self.subTest(shape=name):
                # Local variables in linear memory count too, but for less than one more function.
                self.assertLess(functions[name], maximum + 0.8, (functions, depths))

    def test_calls_into_donner_count_only_until_they_end(self):
        result, transcript = self._run(LARGE_STACK_KIB, ("0", "1", "1", "repeat"))
        self.assertEqual(result.returncode, 0, transcript)
        repeats = re.findall(r"^REPEAT counted=(-?\d+) reported=(\d+) depths=(\S*)$", result.stdout,
                             re.MULTILINE)
        self.assertEqual([counted for counted, _, _ in repeats], ["0"] * 4, transcript)
        first, no_time, no_memory, last = (repeat[1:] for repeat in repeats)
        reported, depths = first
        # The same errors at the same depths each time: for events, and for a name of an attribute.
        self.assertRegex(depths, r"^(RangeError|undefined):(\d+),RangeError:(\d+)"
                         r"(,\1:\2,RangeError:\3){2}$")
        # SPEC: DOM, section 2.9 (inner invoke): an exception of a listener is reported, and
        # dispatchEvent() does not throw it. So if the limit is reached where a listener starts, the
        # script that sent the event does not get the error.
        self.assertEqual(int(reported), depths.count("undefined"), transcript)
        self.assertEqual((no_time, no_memory), (("0", ""), ("0", "")))
        self.assertEqual(last, first)

    def test_call_into_donner_counts_enough_for_the_longest_way(self):
        if not _runs_in_shard(1):
            self.skipTest("Another shard runs this")
        # The script "blur" goes the longest way through Donner that leads back to a script. Node
        # stops it where its stack is full. The difference between two sizes of the stack leaves out
        # what is active before the script.
        stops = []
        for stack_kib in (SMALLER_STACK_KIB, LARGER_STACK_KIB):
            result, transcript = self._run(stack_kib, ("0", "1", "32", "deep:blur"),
                                           node_options=["--stack-trace-limit=100000"])
            stop = re.search(r"^RangeError functions=(\d+) counted=(\d+)$", result.stdout,
                             re.MULTILINE)
            self.assertIsNotNone(stop, "With %d KiB of stack, Node has to stop the script before the "
                                 "limit of the engine does.\n%s" % (stack_kib, transcript))
            stops.append([int(value) for value in stop.groups()])
        (functions, counted), (more_functions, more_counted) = stops
        needed = (MORE_BYTES_FOR_FUNCTION * (more_functions - functions) + 2 * 1024 *
                  (LARGER_STACK_KIB - SMALLER_STACK_KIB))
        ratio = needed / (more_counted - counted)
        print("Stack for each counted byte: %.3f, stops: %s" % (ratio, stops))
        self.assertLess(
            ratio, MAXIMUM_STACK_FOR_COUNTED_BYTE,
            "Calls into Donner need more stack than they count for. Did the way from focus() to a "
            "listener for blur get longer? Then calculate kBytesPerDonnerCall in "
            "donner/script/QuickJsCallStack.cc again, and make it larger. If the version of Node or "
            "the engine changed, check MORE_BYTES_FOR_FUNCTION in this file and kBytesPerCall too.")

    def _check_listener_error(self, caught, reports):
        """Checks one start of the script listenerError. Returns how it ended."""
        # Without "Script error" and the line.
        texts = [report.partition(": ")[2] for report in re.findall(r"\[(.*?)\]", reports)]
        if caught == "undefined":
            # The script got no error. So the innermost listener could not start, or the text of
            # what it threw could not be made. This is reported first.
            self.assertRegex(texts.pop(0) if texts else "", STACK_ERROR + "|" + NO_TEXT, reports)
            end = NO_TEXT if NO_TEXT in reports else "reported"
        else:
            self.assertRegex(caught, STACK_ERROR, reports)
            end = "caught"
        # All other objects have their own text, which is empty.
        self.assertEqual("".join(texts), "", reports)
        return end

    def test_listener_error_reports_from_every_depth(self):
        if not _runs_in_shard(0):
            self.skipTest("Another shard runs this")
        for factor in ("1", "2"):
            result, transcript = self._run(LARGE_STACK_KIB, ("0", "1", factor, "listenerErrors"))
            self.assertEqual(result.returncode, 0, transcript)
            starts = re.findall(r"^START calls=(\d+) caught=(.*?) reports=(.*)$", result.stdout,
                                re.MULTILINE)
            self.assertTrue(starts, transcript)
            ends = collections.Counter()
            for calls, caught, reports in starts:
                with self.subTest(factor=factor, calls=calls):
                    ends[self._check_listener_error(caught, reports)] += 1
            print("Ends of listenerError with %s times the limit, from %d depths: %s" %
                  (factor, len(starts), dict(ends)))
            # The last script had too little stack to send an event, so no depth is missing.
            self.assertRegex(starts[-1][1], STACK_ERROR)
            self.assertEqual(starts[-1][2], "")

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
                # test_listener_error_reports_from_every_depth shows when this script has no text.
                expected = STACK_ERROR + "|" + NO_TEXT if name == "listenerError" else STACK_ERROR
                self.assertRegex(errors, expected)


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
