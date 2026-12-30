"""Checks that the definitions of Donner Tiny agree.

A project that depends on Donner selects Tiny with donner.tiny(), a build in this repository with
--config=tiny, and a test with the `tiny` variant. Bazel reads each of them from a different file.
"""

import ast
import re
import sys
import unittest
from pathlib import Path

from python.runfiles import runfiles

# Runfiles paths of config/extensions.bzl, .bazelrc and build_defs/rules.bzl, from the arguments.
_PATHS = []

_FLAG = re.compile(r"--//donner/(?:svg/renderer|script):(\w+)=(\w+)")


def _read(index):
    location = runfiles.Create().Rlocation(_PATHS[index])
    if location is None:
        raise FileNotFoundError(_PATHS[index])
    return Path(location).read_text(encoding="utf-8")


def _assigned_value(source, name):
    """Returns the expression that Starlark source assigns to `name` at the top level."""
    match = re.search(rf"^{name} = .*?^[)}}]$", source, re.S | re.M)
    if match is None:
        raise AssertionError(f"no {name}")
    return ast.parse(match.group(0)).body[0].value


class TinySettingsTest(unittest.TestCase):

    def setUp(self):
        call = _assigned_value(_read(0), "TINY_DEFAULTS")
        defaults = {word.arg: ast.literal_eval(word.value) for word in call.keywords}
        self.tiny = {
            name: str(defaults[name]).lower()
            for name in ("renderer", "filters", "scripting", "text", "text_full")
        }

    def test_the_bazel_config_selects_the_same_settings(self):
        lines = [line for line in _read(1).splitlines() if line.startswith("common:tiny ")]
        flags = dict(_FLAG.findall("\n".join(lines)))
        flags["renderer"] = flags.pop("renderer_backend")
        self.assertEqual(flags, self.tiny)

    def test_the_test_variant_selects_the_same_settings(self):
        variant = dict(ast.literal_eval(_assigned_value(_read(2), "_VARIANT_SPECS"))["tiny"])
        variant["renderer"] = variant.pop("backend")
        self.assertEqual(variant, self.tiny)


if __name__ == "__main__":
    _PATHS.extend(sys.argv[1:4])
    unittest.main(argv=sys.argv[:1] + sys.argv[4:])
