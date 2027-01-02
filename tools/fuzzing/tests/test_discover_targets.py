"""Discovery preserves full-text editor fuzzers and excludes non-public entrypoints."""

import contextlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent.parent))

from run_continuous_fuzz import discover_targets


def _soak_rule_target(name: str, binary: str, corpus: str) -> dict:
    return {
        "type": "RULE",
        "rule": {
            "name": name,
            "ruleClass": "_fuzzer_soak_test",
            "attribute": [
                {
                    "name": "binary",
                    "type": "LABEL",
                    "stringValue": binary,
                    "explicitlySpecified": True,
                },
                {
                    "name": "corpus",
                    "type": "LABEL",
                    "stringValue": corpus,
                    "explicitlySpecified": True,
                },
            ],
        },
    }


def _filegroup_rule_target(name: str, srcs: list[str]) -> dict:
    return {
        "type": "RULE",
        "rule": {
            "name": name,
            "ruleClass": "filegroup",
            "attribute": [
                {
                    "name": "srcs",
                    "type": "LABEL_LIST",
                    "stringListValue": srcs,
                    "explicitlySpecified": True,
                },
            ],
        },
    }


def _source_file_target(name: str) -> dict:
    return {
        "type": "SOURCE_FILE",
        "sourceFile": {
            "name": name,
        },
    }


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
            environment = kwargs.pop("env")
            assert "GH_TOKEN" not in environment and "GITHUB_TOKEN" not in environment
            assert kwargs == {"cwd": self.repo_root, "capture_output": True, "text": True}
            query = command[2]
            if "--output=streamed_jsonproto" in command:
                return subprocess.CompletedProcess(command, 0, stdout="", stderr="")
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

        soak_jsonproto = "\n".join(
            json.dumps(entry)
            for entry in [
                _soak_rule_target(
                    "//donner/svg/text:font_decoder_fuzzer_soak",
                    binary="//donner/svg/text:font_decoder_fuzzer_bin",
                    corpus="//donner/svg/text:font_decoder_fuzzer_corpus",
                ),
                _filegroup_rule_target(
                    "//donner/svg/text:font_decoder_fuzzer_corpus",
                    srcs=[
                        "//donner/svg/text:tests/font_decoder_corpus/bitmap_emoji_subset.ttf",
                        "//donner/base/fonts:testdata/valid-001.woff",
                        "//donner/base/fonts:tests/sfnt_utils_corpus/cff-letter.otf",
                        "//third_party/public-sans:PublicSans-Medium.otf",
                    ],
                ),
                _soak_rule_target(
                    "//donner/svg/text:open_type_svg_glyph_fuzzer_soak",
                    binary="//donner/svg/text:open_type_svg_glyph_fuzzer_bin",
                    corpus="//donner/svg/text:open_type_svg_glyph_fuzzer_corpus",
                ),
                _filegroup_rule_target(
                    "//donner/svg/text:open_type_svg_glyph_fuzzer_corpus",
                    srcs=[
                        "//donner/svg/text:tests/opentype_svg_glyph_corpus/svg-unmodified",
                    ],
                ),
                _source_file_target(
                    "//donner/svg/text:tests/font_decoder_corpus/bitmap_emoji_subset.ttf",
                ),
                _source_file_target("//donner/base/fonts:testdata/valid-001.woff"),
                _source_file_target("//donner/base/fonts:tests/sfnt_utils_corpus/cff-letter.otf"),
                _source_file_target("//third_party/public-sans:PublicSans-Medium.otf"),
                _source_file_target(
                    "//donner/svg/text:tests/opentype_svg_glyph_corpus/svg-unmodified",
                ),
            ]
        ) + "\n"

        def bazel_query(command, **kwargs):
            if "--output=streamed_jsonproto" in command:
                return subprocess.CompletedProcess(command, 0, stdout=soak_jsonproto, stderr="")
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
            if "--output=streamed_jsonproto" in command:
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

    def test_declared_corpus_query_strips_github_tokens(self):
        declared_query_envs: list[object] = []

        def bazel_query(command, **kwargs):
            if "--output=streamed_jsonproto" in command:
                declared_query_envs.append(kwargs.get("env"))
                return subprocess.CompletedProcess(command, 0, stdout="", stderr="")
            return subprocess.CompletedProcess(
                command, 0, stdout="//donner/svg/text:font_decoder_fuzzer_bin\n", stderr=""
            )

        tokens = {"GH_TOKEN": "secret-gh-token", "GITHUB_TOKEN": "secret-github-token"}
        with mock.patch.dict(os.environ, tokens), mock.patch(
            "run_continuous_fuzz.subprocess.run", side_effect=bazel_query
        ), contextlib.redirect_stderr(io.StringIO()):
            discover_targets(self.repo_root)

        self.assertEqual(
            len(declared_query_envs),
            1,
            f"input={tokens!r}: declared corpus query ran {len(declared_query_envs)} times, expected 1",
        )
        env = declared_query_envs[0]
        self.assertIsNotNone(
            env,
            f"input={tokens!r}: declared corpus query received env=None, expected dict without tokens",
        )
        for token_name in ("GH_TOKEN", "GITHUB_TOKEN"):
            self.assertNotIn(
                token_name,
                env,
                f"input={tokens!r}: declared corpus query env contained {token_name}={env.get(token_name)!r}, "
                f"expected {token_name} to be absent",
            )

    def test_declared_corpus_files_filled_for_suffixed_configuration(self):
        seed_rel = "donner/svg/text/tests/font_decoder_corpus/bitmap_emoji_subset.ttf"
        seed_path = self.repo_root / seed_rel
        seed_path.parent.mkdir(parents=True, exist_ok=True)
        seed_path.write_bytes(b"seed")

        soak_jsonproto = "\n".join(
            json.dumps(entry)
            for entry in [
                _soak_rule_target(
                    "//donner/svg/text:font_decoder_fuzzer_soak",
                    binary="//donner/svg/text:font_decoder_fuzzer_bin",
                    corpus="//donner/svg/text:font_decoder_fuzzer_corpus",
                ),
                _filegroup_rule_target(
                    "//donner/svg/text:font_decoder_fuzzer_corpus",
                    srcs=[f"//donner/svg/text:{seed_rel.removeprefix('donner/svg/text/')}"],
                ),
                _source_file_target(
                    f"//donner/svg/text:{seed_rel.removeprefix('donner/svg/text/')}",
                ),
            ]
        ) + "\n"

        def bazel_query(command, **kwargs):
            if "--output=streamed_jsonproto" in command:
                return subprocess.CompletedProcess(command, 0, stdout=soak_jsonproto, stderr="")
            return subprocess.CompletedProcess(
                command, 0, stdout="//donner/svg/text:font_decoder_fuzzer_bin\n", stderr=""
            )

        with mock.patch("run_continuous_fuzz.subprocess.run", side_effect=bazel_query):
            targets = discover_targets(self.repo_root, configuration="text-full")

        self.assertEqual(
            [t.name for t in targets],
            ["font_decoder_fuzzer.text-full"],
            f"configuration='text-full': got names {[t.name for t in targets]!r}, "
            "expected ['font_decoder_fuzzer.text-full']",
        )
        self.assertEqual(
            targets[0].corpus_files,
            [seed_path],
            f"configuration='text-full', target.name={targets[0].name!r}: "
            f"got corpus_files={targets[0].corpus_files!r}, expected {[seed_path]!r}",
        )


if __name__ == "__main__":
    unittest.main()
