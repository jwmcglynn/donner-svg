"""Discovery preserves full-text editor fuzzers and excludes non-public entrypoints."""

import contextlib
import io
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from run_continuous_fuzz import discover_targets


class DiscoverTargetsTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.repo_root = Path(directory.name)

    def test_discovers_public_native_and_transitioned_fuzzers(self):
        rules = [
            ("cc_binary rule", "//donner/base:parser_fuzzer_bin", ["fuzz_target"]),
            *[
                (
                    "donner_multi_transitioned_binary rule",
                    f"//donner/editor/tests:{name}_bin",
                    ["fuzz_target"],
                )
                for name in (
                    "editor_state_machine_fuzzer",
                    "inspector_ui_fuzzer",
                    "viewport_svg_export_roundtrip_fuzzer",
                    "shape_clipboard_paste_fuzzer",
                )
            ],
            (
                'cc_binary rule',
                '//donner/editor/tests:inspector_ui_fuzzer_bin_impl',
                ['manual', 'fuzz_target'],
            ),
            (
                '_donner_multi_transitioned_test rule',
                '//donner/editor/tests:inspector_ui_fuzzer',
                ['fuzz_target'],
            ),
            (
                '_fuzzer_soak_test rule',
                '//donner/editor/tests:inspector_ui_fuzzer_soak',
                ['fuzz_target'],
            ),
            ("donner_multi_transitioned_binary rule", "//tools:unrelated_bin", []),
            (
                'other_donner_multi_transitioned_binary rule',
                '//tools:unrelated_fuzzer_bin',
                ['fuzz_target'],
            ),
            ("cc_binary_other rule", "//tools:other_fuzzer_bin", ["fuzz_target"]),
        ]

        def bazel_query(command, **kwargs):
            assert command[:2] == ["bazel", "query"]
            assert kwargs == {"cwd": self.repo_root, "capture_output": True, "text": True}
            query = command[2]
            if "--output=xml" in command:
                return subprocess.CompletedProcess(command, 0, stdout="<query version=\"2\"/>", stderr="")
            assert 'attr(tags, "fuzz_target", //...)' in query
            kind_match = re.search(r'kind\("([^"\n]+)", //\.\.\.\)', query)
            assert kind_match is not None
            kind_pattern = re.compile(kind_match[1])
            selected = [
                label for kind, label, tags in rules
                if "fuzz_target" in tags and kind_pattern.search(kind)
            ]
            return subprocess.CompletedProcess(command, 0, stdout="\n".join(selected), stderr="")

        with mock.patch("run_continuous_fuzz.subprocess.run", side_effect=bazel_query):
            targets = discover_targets(self.repo_root)
        self.assertEqual([target.name for target in targets], [
            "editor_state_machine_fuzzer",
            "inspector_ui_fuzzer",
            "parser_fuzzer",
            "shape_clipboard_paste_fuzzer",
            "viewport_svg_export_roundtrip_fuzzer",
        ])

    def test_discovers_declared_corpus_files_for_font_fuzzers(self):
        # Set up cross-package and non-standard corpus files like font_decoder_fuzzer and
        # open_type_svg_glyph_fuzzer declare in BUILD.bazel.
        files = [
            "donner/svg/text/tests/font_decoder_corpus/bitmap_emoji_subset.ttf",
            "donner/base/fonts/testdata/valid-001.woff",
            "donner/base/fonts/tests/sfnt_utils_corpus/cff-letter.otf",
            "third_party/public-sans/PublicSans-Medium.otf",
            "donner/svg/text/tests/opentype_svg_glyph_corpus/svg-unmodified",
        ]
        for rel in files:
            path = self.repo_root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"seed")

        soak_xml = """\
<query version="2">
  <rule class="_fuzzer_soak_test" name="//donner/svg/text:font_decoder_fuzzer_soak">
    <label name="binary" value="//donner/svg/text:font_decoder_fuzzer_bin"/>
    <label name="corpus" value="//donner/svg/text:font_decoder_fuzzer_corpus"/>
  </rule>
  <rule class="filegroup" name="//donner/svg/text:font_decoder_fuzzer_corpus">
    <list name="srcs">
      <label value="//donner/svg/text:tests/font_decoder_corpus/bitmap_emoji_subset.ttf"/>
      <label value="//donner/base/fonts:testdata/valid-001.woff"/>
      <label value="//donner/base/fonts:tests/sfnt_utils_corpus/cff-letter.otf"/>
      <label value="//third_party/public-sans:PublicSans-Medium.otf"/>
    </list>
  </rule>
  <rule class="_fuzzer_soak_test" name="//donner/svg/text:open_type_svg_glyph_fuzzer_soak">
    <label name="binary" value="//donner/svg/text:open_type_svg_glyph_fuzzer_bin"/>
    <label name="corpus" value="//donner/svg/text:open_type_svg_glyph_fuzzer_corpus"/>
  </rule>
  <rule class="filegroup" name="//donner/svg/text:open_type_svg_glyph_fuzzer_corpus">
    <list name="srcs">
      <label value="//donner/svg/text:tests/opentype_svg_glyph_corpus/svg-unmodified"/>
    </list>
  </rule>
  <source-file name="//donner/svg/text:tests/font_decoder_corpus/bitmap_emoji_subset.ttf"/>
  <source-file name="//donner/base/fonts:testdata/valid-001.woff"/>
  <source-file name="//donner/base/fonts:tests/sfnt_utils_corpus/cff-letter.otf"/>
  <source-file name="//third_party/public-sans:PublicSans-Medium.otf"/>
  <source-file name="//donner/svg/text:tests/opentype_svg_glyph_corpus/svg-unmodified"/>
</query>
"""

        def bazel_query(command, **kwargs):
            if "--output=xml" in command:
                return subprocess.CompletedProcess(command, 0, stdout=soak_xml, stderr="")
            return subprocess.CompletedProcess(
                command,
                0,
                stdout=(
                    "//donner/svg/text:font_decoder_fuzzer_bin\n"
                    "//donner/svg/text:open_type_svg_glyph_fuzzer_bin\n"
                ),
                stderr="",
            )

        with mock.patch("run_continuous_fuzz.subprocess.run", side_effect=bazel_query):
            targets = discover_targets(self.repo_root)

        by_name = {t.name: t for t in targets}
        self.assertEqual(
            sorted(by_name["font_decoder_fuzzer"].corpus_files),
            sorted([
                self.repo_root / "donner/svg/text/tests/font_decoder_corpus/bitmap_emoji_subset.ttf",
                self.repo_root / "donner/base/fonts/testdata/valid-001.woff",
                self.repo_root / "donner/base/fonts/tests/sfnt_utils_corpus/cff-letter.otf",
                self.repo_root / "third_party/public-sans/PublicSans-Medium.otf",
            ]),
        )
        self.assertEqual(
            by_name["open_type_svg_glyph_fuzzer"].corpus_files,
            [self.repo_root / "donner/svg/text/tests/opentype_svg_glyph_corpus/svg-unmodified"],
        )

    def test_warns_when_the_query_for_the_declared_corpus_fails(self):
        def bazel_query(command, **kwargs):
            if "--output=xml" in command:
                return subprocess.CompletedProcess(command, 7, stdout="", stderr="no such package")
            return subprocess.CompletedProcess(
                command, 0, stdout="//donner/svg/text:font_decoder_fuzzer_bin\n", stderr="")

        stderr = io.StringIO()
        with mock.patch("run_continuous_fuzz.subprocess.run", side_effect=bazel_query):
            with contextlib.redirect_stderr(stderr):
                targets = discover_targets(self.repo_root)

        self.assertEqual([(t.name, t.corpus_files) for t in targets], [("font_decoder_fuzzer", [])])
        self.assertIn("WARNING", stderr.getvalue())
        self.assertIn("no such package", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
