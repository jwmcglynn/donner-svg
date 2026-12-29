"""Assert the actual private renderer fixture configuration after its Bazel transition."""

import json
from pathlib import Path
import sys
import unittest


class GeodeBrowserTransitionTest(unittest.TestCase):
    def test_selects_basic_text_independently_of_the_ambient_tier(self):
        configuration = json.loads(Path(sys.argv[1]).read_text())
        del configuration["cxxopts"]
        self.assertEqual(configuration, {
            "renderer_backend": "geode", "text": True, "text_full": False,
            "geode_enabled": True, "browser_backend": True, "renderer_wasm_enabled": True,
            "compilation_mode": "opt",
        })

    def test_compiles_with_the_options_of_the_standalone_module(self):
        # The module's profile sets this option. Without it the two builds share no compile.
        self.assertIn("-fconstexpr-steps=10000000",
                      json.loads(Path(sys.argv[1]).read_text())["cxxopts"])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
