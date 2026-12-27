"""Pins the shipped default of the WebP build setting.

WebP decoding is built in unless a build asks otherwise. The default is written in four places:
the module extension's defaults, the configuration repository this module generates from them,
the fallback of the `//donner/svg/resources:webp` flag, and the `DONNER_WEBP` option of the
generated CMake build. The files are read rather than the flag's value, so that a build that sets
`--//donner/svg/resources:webp=false` on purpose still runs this test.
"""

import re
import sys
import unittest
from pathlib import Path

from python.runfiles import runfiles

_UPDATE = ("the shipped default of //donner/svg/resources:webp changed; update this test and "
           "docs/building.md together")

# Runfiles paths of the module extension, the generated configuration, the flag's BUILD file and
# the CMake generator, in that order, from the test's arguments.
_PATHS = []


def _read(index):
    location = runfiles.Create().Rlocation(_PATHS[index])
    if location is None:
        raise FileNotFoundError(_PATHS[index])
    return Path(location).read_text(encoding="utf-8")


class WebpDefaultTest(unittest.TestCase):

    def test_the_module_extension_defaults_to_webp(self):
        defaults = re.search(r"_DEFAULTS = dict\((.*?)\n\)", _read(0), re.S)
        self.assertIsNotNone(defaults, "config/extensions.bzl has no _DEFAULTS")
        self.assertRegex(defaults.group(1), r"\n\s*webp = True,", _UPDATE)

    def test_this_module_is_configured_with_webp(self):
        self.assertRegex(_read(1), r'"webp": True,', _UPDATE)

    def test_the_flag_falls_back_to_webp(self):
        self.assertIn('build_setting_default = DONNER_CONFIG.get("webp", True)', _read(2), _UPDATE)

    def test_the_cmake_option_defaults_to_on(self):
        option = re.search(r'option\(DONNER_WEBP .*?\\" (ON|OFF)\)', _read(3), re.S)
        self.assertIsNotNone(option, "gen_cmakelists.py writes no DONNER_WEBP option")
        self.assertEqual(option.group(1), "ON", _UPDATE)


if __name__ == "__main__":
    _PATHS.extend(sys.argv[1:5])
    unittest.main(argv=sys.argv[:1] + sys.argv[5:])
