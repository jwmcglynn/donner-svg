"""Runs documents with scripts in WebAssembly modules with different amounts of stack.

Emscripten gives a module 64 KiB of stack by default, which is too little for scripts. A document must
then run none, say so once, and leave the module able to draw the next one.
"""

import re
import sys
import unittest

import wasm_module

BLUE = "0080ffff"
ORANGE = "ff8000ff"

# The one diagnostic of a document whose scripts do not run. The program puts its kind in front.
REFUSAL = (r"^\[stack: Script error: Scripts need 256 KiB of free stack, but this thread has (\d+) KiB\. "
           r"Link the module with -sSTACK_SIZE=524288 or more\]$")


class ScriptStackSizeTest(unittest.TestCase):
    def _run(self, stack_kib):
        """Runs the module with this stack. Returns the values of each line by its name."""
        name = "script_stack_size_%d_module.js" % stack_kib
        glue = [path for path in sys.argv[1:] if path.endswith("/" + name)]
        self.assertEqual(len(glue), 1, sys.argv[1:])
        result, transcript = wasm_module.run(glue[0])
        self.assertEqual(result.returncode, 0, transcript)
        lines = re.findall(r"^(\w+) ran=(\d) color=(\w+) errors=(.*)$", result.stdout, re.MULTILINE)
        self.assertEqual([line[0] for line in lines], ["SCRIPTS", "NO_SCRIPTS", "THREAD"],
                         transcript)
        return {line[0]: line[1:] for line in lines}

    def _expect_refusal(self, errors, stack_kib):
        self.assertRegex(errors, REFUSAL)
        self.assertLess(int(re.match(REFUSAL, errors).group(1)), stack_kib)

    def _expect_no_scripts(self, stack_kib):
        lines = self._run(stack_kib)
        ran, color, errors = lines["SCRIPTS"]
        self._expect_refusal(errors, stack_kib)
        self.assertEqual((ran, color), ("0", BLUE))
        self.assertEqual(lines["NO_SCRIPTS"], ("0", ORANGE, ""))

    def test_default_stack_of_emscripten_runs_no_script(self):
        self._expect_no_scripts(64)

    def test_stack_with_less_than_the_minimum_free_runs_no_script(self):
        self._expect_no_scripts(256)

    def test_documented_stack_runs_scripts(self):
        lines = self._run(512)
        self.assertEqual(lines["SCRIPTS"], ("1", BLUE, ""))
        self.assertEqual(lines["NO_SCRIPTS"], ("0", ORANGE, ""))

    def test_thread_with_less_stack_ends_the_scripts_once(self):
        ran, _, errors = self._run(512)["THREAD"]
        self._expect_refusal(errors, 128)
        self.assertEqual(ran, "0")


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
