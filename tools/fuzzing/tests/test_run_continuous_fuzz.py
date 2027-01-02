"""Tests for run_continuous_fuzz.py."""

import functools
import json
import os
import select
import shutil
import subprocess
import textwrap
import time
from io import StringIO
from pathlib import Path
import unittest
from unittest import mock

import sys
sys.path.insert(0, str(Path(__file__).parent.parent))

from fuzzer_sandbox import fuzzer_environment
from tests.tool_test_case import ToolTestCase
from run_continuous_fuzz import (
    CONFIGURATIONS,
    DEFAULT_CONFIGURATION,
    FuzzerStats,
    FuzzerTarget,
    STATS_LINE_RE,
    EXECS_PER_SEC_RE,
    FINAL_STAT_RE,
    _collect_crashes,
    _seed_corpus,
    build_targets,
    find_corpus_dir,
    parse_bazel_query_output,
    parse_stats_line,
    print_summary,
    write_run_report,
    run_fuzzer,
)


# ============================================================================
# parse_bazel_query_output
# ============================================================================

class TestParseBazelQueryOutput(ToolTestCase):
    def test_parses_standard_output(self):
        output = textwrap.dedent("""\
            //donner/base/parser:number_parser_fuzzer_bin
            //donner/css/parser:color_parser_fuzzer_bin
            //donner/svg/parser:svg_parser_fuzzer_bin
        """)
        result = parse_bazel_query_output(output)
        self.assertEqual(len(result), 3)
        self.assertEqual(result[0], ("//donner/css/parser:color_parser_fuzzer_bin", "color_parser_fuzzer"))
        self.assertEqual(result[1], ("//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"))
        self.assertEqual(result[2], ("//donner/svg/parser:svg_parser_fuzzer_bin", "svg_parser_fuzzer"))

    def test_sorted_by_name(self):
        output = "//z:z_fuzzer_bin\n//a:a_fuzzer_bin\n//m:m_fuzzer_bin\n"
        result = parse_bazel_query_output(output)
        names = [name for _, name in result]
        self.assertEqual(names, ["a_fuzzer", "m_fuzzer", "z_fuzzer"])

    def test_skips_non_bin_targets(self):
        output = textwrap.dedent("""\
            //donner/base/parser:number_parser_fuzzer_bin
            //donner/base/parser:number_parser_fuzzer_soak
            //donner/base/parser:number_parser_fuzzer
        """)
        result = parse_bazel_query_output(output)
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0][1], "number_parser_fuzzer")

    def test_name_filter(self):
        output = textwrap.dedent("""\
            //donner/base/parser:number_parser_fuzzer_bin
            //donner/css/parser:color_parser_fuzzer_bin
            //donner/svg/parser:svg_parser_fuzzer_bin
        """)
        result = parse_bazel_query_output(output, name_filter="svg")
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0][1], "svg_parser_fuzzer")

    def test_filter_no_match(self):
        output = "//donner/base/parser:number_parser_fuzzer_bin\n"
        result = parse_bazel_query_output(output, name_filter="nonexistent")
        self.assertEqual(result, [])

    def test_empty_output(self):
        self.assertEqual(parse_bazel_query_output(""), [])
        self.assertEqual(parse_bazel_query_output("  \n  \n"), [])

    def test_handles_whitespace(self):
        output = "  //donner/base:foo_fuzzer_bin  \n\n  //donner/css:bar_fuzzer_bin\n"
        result = parse_bazel_query_output(output)
        self.assertEqual(len(result), 2)


# ============================================================================
# find_corpus_dir
# ============================================================================

class TestFindCorpusDir(ToolTestCase):
    def test_standard_convention(self):
        """Fuzzer name minus _fuzzer suffix + _corpus in tests/ subdir."""
        (self.tmp_path / "donner/base/parser/tests/number_parser_corpus").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/parser/tests/number_parser_corpus")

    def test_full_name_convention(self):
        """Falls back to full name with _corpus suffix."""
        (self.tmp_path / "donner/base/parser/tests/number_parser_fuzzer_corpus").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/parser/tests/number_parser_fuzzer_corpus")

    def test_testdata_in_package(self):
        """Falls back to testdata/ in the package dir (e.g., woff_parser_fuzzer)."""
        (self.tmp_path / "donner/base/fonts/testdata").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/fonts:woff_parser_fuzzer_bin", "woff_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/fonts/testdata")

    def test_testdata_in_tests_subdir(self):
        """testdata/ in tests/ subdir is preferred over package root."""
        (self.tmp_path / "donner/base/fonts/tests/testdata").mkdir(parents=True)
        (self.tmp_path / "donner/base/fonts/testdata").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/fonts:woff_parser_fuzzer_bin", "woff_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/fonts/tests/testdata")

    def test_corpus_in_package_root(self):
        """Corpus dir directly in the package (not tests/ subdir)."""
        (self.tmp_path / "donner/base/parser/number_parser_corpus").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/parser/number_parser_corpus")

    def test_no_corpus_found(self):
        (self.tmp_path / "donner/base/parser").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"
        )
        self.assertIsNone(result)

    def test_tests_dir_preferred_over_package_root(self):
        """tests/ subdir is checked before package root."""
        (self.tmp_path / "donner/base/parser/tests/number_parser_corpus").mkdir(parents=True)
        (self.tmp_path / "donner/base/parser/number_parser_corpus").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/parser:number_parser_fuzzer_bin", "number_parser_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/parser/tests/number_parser_corpus")

    def test_name_without_fuzzer_suffix(self):
        """Target name that doesn't end in _fuzzer."""
        (self.tmp_path / "donner/base/encoding/tests/decompress_corpus").mkdir(parents=True)
        result = find_corpus_dir(
            self.tmp_path, "//donner/base/encoding:decompress_fuzzer_bin", "decompress_fuzzer"
        )
        self.assertEqual(result, self.tmp_path / "donner/base/encoding/tests/decompress_corpus")


# ============================================================================
# parse_stats_line
# ============================================================================

class TestParseStatsLine(ToolTestCase):
    def test_new_line(self):
        line = "#29\tNEW    cov: 727 ft: 841 corp: 12/341b exec/s: 0 rss: 34Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["total_execs"], 29)
        self.assertEqual(result["coverage"], 727)
        self.assertEqual(result["features"], 841)
        self.assertEqual(result["corpus_size"], 12)
        self.assertEqual(result["execs_per_sec"], 0)

    def test_reduce_line(self):
        line = "#5553320\tREDUCE cov: 793 ft: 1035 corp: 67/1847b lim: 4096 exec/s: 58456 rss: 486Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["total_execs"], 5553320)
        self.assertEqual(result["coverage"], 793)
        self.assertEqual(result["features"], 1035)
        self.assertEqual(result["corpus_size"], 67)
        self.assertEqual(result["execs_per_sec"], 58456)

    def test_done_line(self):
        line = "#7049312\tDONE   cov: 793 ft: 1035 corp: 67/1843b lim: 4096 exec/s: 58258 rss: 486Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["total_execs"], 7049312)
        self.assertEqual(result["coverage"], 793)

    def test_inited_line(self):
        line = "#5\tINITED cov: 215 ft: 270 corp: 4/119b exec/s: 0 rss: 33Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["total_execs"], 5)
        self.assertEqual(result["coverage"], 215)
        self.assertEqual(result["corpus_size"], 4)

    def test_final_stat_line(self):
        line = "stat::number_of_executed_units: 550034"
        result = parse_stats_line(line)
        self.assertEqual(result["final_stat_key"], "number_of_executed_units")
        self.assertEqual(result["final_stat_value"], 550034)

    def test_final_stat_peak_rss(self):
        line = "stat::peak_rss_mb: 486"
        result = parse_stats_line(line)
        self.assertEqual(result["final_stat_key"], "peak_rss_mb")
        self.assertEqual(result["final_stat_value"], 486)

    def test_exec_per_sec_standalone(self):
        """exec/s can appear in lines that don't match the full stats pattern."""
        line = "some other text exec/s: 12345 more text"
        result = parse_stats_line(line)
        self.assertEqual(result["execs_per_sec"], 12345)

    def test_non_stats_line(self):
        self.assertIsNone(parse_stats_line("INFO: Running with entropic power schedule"))
        self.assertIsNone(parse_stats_line(""))
        self.assertIsNone(parse_stats_line("INFO: Seed: 3969154939"))

    def test_new_func_line(self):
        line = "\tNEW_FUNC[1/184]: 0xb92a03dc333c"
        self.assertIsNone(parse_stats_line(line))

    def test_large_corpus_with_kb_suffix(self):
        line = "#100000\tNEW    cov: 5000 ft: 8000 corp: 500/2048Kb exec/s: 10000 rss: 512Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["corpus_size"], 500)
        self.assertEqual(result["coverage"], 5000)

    def test_pulse_line(self):
        line = "#1048576\tpulse  cov: 793 ft: 1035 corp: 67/1843b lim: 4096 exec/s: 60000 rss: 500Mb"
        result = parse_stats_line(line)
        self.assertEqual(result["coverage"], 793)
        self.assertEqual(result["execs_per_sec"], 60000)


# ============================================================================
# Regex patterns (direct tests)
# ============================================================================

class TestRegexPatterns(ToolTestCase):
    def test_stats_line_re_groups(self):
        line = "#12345\tREDUCE cov: 1234 ft: 5678 corp: 100/50Kb"
        m = STATS_LINE_RE.search(line)
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), "12345")  # execs
        self.assertEqual(m.group(2), "1234")   # cov
        self.assertEqual(m.group(3), "5678")   # ft
        self.assertEqual(m.group(4), "100")    # corp count
        self.assertEqual(m.group(5), "50Kb")   # corp size

    def test_execs_per_sec_re(self):
        m = EXECS_PER_SEC_RE.search("exec/s: 58456")
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), "58456")

    def test_final_stat_re(self):
        m = FINAL_STAT_RE.search("stat::number_of_executed_units: 550034")
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), "number_of_executed_units")
        self.assertEqual(m.group(2), "550034")


# ============================================================================
# _collect_crashes
# ============================================================================

class TestCollectCrashes(ToolTestCase):
    def test_collects_crash_files(self):
        (self.tmp_path / "crash-abc123").write_bytes(b"data")
        (self.tmp_path / "timeout-def456").write_bytes(b"data")
        (self.tmp_path / "oom-ghi789").write_bytes(b"data")
        (self.tmp_path / "leak-jkl012").write_bytes(b"data")
        result = _collect_crashes(self.tmp_path)
        self.assertEqual(len(result), 4)
        names = {Path(f).name for f in result}
        self.assertEqual(names, {"crash-abc123", "timeout-def456", "oom-ghi789", "leak-jkl012"})

    def test_ignores_non_crash_files(self):
        (self.tmp_path / "crash-abc123").write_bytes(b"data")
        (self.tmp_path / "some_other_file").write_bytes(b"data")
        (self.tmp_path / "corpus_input_01").write_bytes(b"data")
        result = _collect_crashes(self.tmp_path)
        self.assertEqual(len(result), 1)

    def test_empty_directory(self):
        self.assertEqual(_collect_crashes(self.tmp_path), [])

    def test_ignores_subdirectories(self):
        (self.tmp_path / "crash-abc123").mkdir()
        self.assertEqual(_collect_crashes(self.tmp_path), [])


# ============================================================================
# _seed_corpus
# ============================================================================

class TestSeedCorpus(ToolTestCase):
    def test_seeds_from_intree(self):
        corpus_dir = self.tmp_path / "intree_corpus"
        corpus_dir.mkdir()
        (corpus_dir / "seed1").write_bytes(b"input1")
        (corpus_dir / "seed2").write_bytes(b"input2")

        work_dir = self.tmp_path / "work"
        work_dir.mkdir()

        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="fuzzer", corpus_dir=corpus_dir
        )
        _seed_corpus(target, work_dir, None)

        self.assertEqual((work_dir / "seed1").read_bytes(), b"input1")
        self.assertEqual((work_dir / "seed2").read_bytes(), b"input2")

    def test_seeds_from_persistent(self):
        persistent_dir = self.tmp_path / "persistent"
        (persistent_dir / "fuzzer").mkdir(parents=True)
        (persistent_dir / "fuzzer" / "persist1").write_bytes(b"p1")

        work_dir = self.tmp_path / "work"
        work_dir.mkdir()

        target = FuzzerTarget(label="//test:fuzzer_bin", name="fuzzer")
        _seed_corpus(target, work_dir, persistent_dir)

        self.assertEqual((work_dir / "persist1").read_bytes(), b"p1")

    def test_intree_takes_precedence_over_persistent(self):
        """If same-named file exists in both, in-tree (copied first) wins."""
        corpus_dir = self.tmp_path / "intree"
        corpus_dir.mkdir()
        (corpus_dir / "conflict").write_bytes(b"intree_version")

        persistent_dir = self.tmp_path / "persistent"
        (persistent_dir / "fuzzer").mkdir(parents=True)
        (persistent_dir / "fuzzer" / "conflict").write_bytes(b"persistent_version")

        work_dir = self.tmp_path / "work"
        work_dir.mkdir()

        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="fuzzer", corpus_dir=corpus_dir
        )
        _seed_corpus(target, work_dir, persistent_dir)

        self.assertEqual((work_dir / "conflict").read_bytes(), b"intree_version")

    def test_no_corpus_dirs(self):
        work_dir = self.tmp_path / "work"
        work_dir.mkdir()
        target = FuzzerTarget(label="//test:fuzzer_bin", name="fuzzer")
        _seed_corpus(target, work_dir, None)
        self.assertEqual(list(work_dir.iterdir()), [])

    def test_merges_both_sources(self):
        corpus_dir = self.tmp_path / "intree"
        corpus_dir.mkdir()
        (corpus_dir / "from_intree").write_bytes(b"a")

        persistent_dir = self.tmp_path / "persistent"
        (persistent_dir / "fuzzer").mkdir(parents=True)
        (persistent_dir / "fuzzer" / "from_persistent").write_bytes(b"b")

        work_dir = self.tmp_path / "work"
        work_dir.mkdir()

        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="fuzzer", corpus_dir=corpus_dir
        )
        _seed_corpus(target, work_dir, persistent_dir)

        self.assertTrue((work_dir / "from_intree").exists(), work_dir / "from_intree")
        self.assertTrue((work_dir / "from_persistent").exists(), work_dir / "from_persistent")

    def test_seeds_declared_corpus_files_with_basename_collisions(self):
        dir_a = self.tmp_path / "pkg_a"
        dir_b = self.tmp_path / "pkg_b"
        dir_a.mkdir()
        dir_b.mkdir()
        file_a = dir_a / "seed.otf"
        file_b = dir_b / "seed.otf"
        file_a.write_bytes(b"font_a")
        file_b.write_bytes(b"font_b")

        work_dir = self.tmp_path / "work"
        work_dir.mkdir()

        target = FuzzerTarget(
            label="//donner/svg/text:font_decoder_fuzzer_bin",
            name="font_decoder_fuzzer",
            corpus_files=[file_a, file_b],
        )
        _seed_corpus(target, work_dir, None)

        seeded_contents = sorted(f.read_bytes() for f in work_dir.iterdir() if f.is_file())
        self.assertEqual(seeded_contents, [b"font_a", b"font_b"])


# ============================================================================
# fuzzer_environment
# ============================================================================

class TestFuzzerEnvironment(ToolTestCase):
    def test_sets_runfiles_manifest_file_without_runfiles_dir(self):
        binary = self.tmp_path / "font_decoder_fuzzer_bin"
        binary.write_bytes(b"")
        manifest = self.tmp_path / "font_decoder_fuzzer_bin.runfiles_manifest"
        manifest.write_text("donner/font.ttf /path/to/font.ttf\n")

        tokens = {"GH_TOKEN": "secret-gh", "GITHUB_TOKEN": "secret-github"}
        with mock.patch.dict(os.environ, tokens):
            env = fuzzer_environment(binary)

        expected = str(manifest.resolve())
        self.assertEqual(
            env.get("RUNFILES_MANIFEST_FILE"),
            expected,
            f"binary={binary!r} (no .runfiles dir, manifest={manifest!r}): "
            f"got RUNFILES_MANIFEST_FILE={env.get('RUNFILES_MANIFEST_FILE')!r}, expected {expected!r}",
        )
        self.assertNotIn(
            "RUNFILES_DIR",
            env,
            f"binary={binary!r} (no .runfiles dir): got RUNFILES_DIR={env.get('RUNFILES_DIR')!r}, "
            "expected absent",
        )
        self.assertNotIn(
            "TEST_SRCDIR",
            env,
            f"binary={binary!r} (no .runfiles dir): got TEST_SRCDIR={env.get('TEST_SRCDIR')!r}, "
            "expected absent",
        )
        for token_name in ("GH_TOKEN", "GITHUB_TOKEN"):
            self.assertNotIn(
                token_name,
                env,
                f"binary={binary!r}, caller env={tokens!r}: leaked {token_name}={env.get(token_name)!r}, "
                "expected absent",
            )

    def test_prefers_runfiles_dir_over_manifest_file(self):
        binary = self.tmp_path / "font_decoder_fuzzer_bin"
        binary.write_bytes(b"")
        runfiles_dir = self.tmp_path / "font_decoder_fuzzer_bin.runfiles"
        runfiles_dir.mkdir()
        manifest = self.tmp_path / "font_decoder_fuzzer_bin.runfiles_manifest"
        manifest.write_text("donner/font.ttf /path/to/font.ttf\n")

        env = fuzzer_environment(binary)

        expected_dir = str(runfiles_dir.resolve())
        self.assertEqual(
            env.get("RUNFILES_DIR"),
            expected_dir,
            f"binary={binary!r} (.runfiles dir and manifest both exist): "
            f"got RUNFILES_DIR={env.get('RUNFILES_DIR')!r}, expected {expected_dir!r}",
        )
        self.assertEqual(
            env.get("TEST_SRCDIR"),
            expected_dir,
            f"binary={binary!r} (.runfiles dir and manifest both exist): "
            f"got TEST_SRCDIR={env.get('TEST_SRCDIR')!r}, expected {expected_dir!r}",
        )
        self.assertNotIn(
            "RUNFILES_MANIFEST_FILE",
            env,
            f"binary={binary!r} (.runfiles dir={runfiles_dir!r} and manifest={manifest!r}): "
            f"got RUNFILES_MANIFEST_FILE={env.get('RUNFILES_MANIFEST_FILE')!r}, expected absent",
        )


# ============================================================================
# run_fuzzer
# ============================================================================

class TestRunFuzzer(ToolTestCase):
    def test_no_binary(self):
        target = FuzzerTarget(label="//test:fuzzer_bin", name="test_fuzzer")
        stats = run_fuzzer(target, self.tmp_path, fuzzer_time=10, input_timeout=2,
                           rss_limit_mb=512, persistent_corpus_dir=None)
        self.assertEqual(stats.exit_reason, "no_binary")
        self.assertEqual(stats.total_execs, 0)

    def test_deadline_before_start(self):
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="test_fuzzer",
            binary_path=Path("/usr/bin/true"),
        )
        stats = run_fuzzer(
            target, self.tmp_path, fuzzer_time=10, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            global_deadline=time.monotonic() - 1,  # Already past
        )
        self.assertEqual(stats.exit_reason, "deadline")

    def test_creates_output_directories(self):
        """Even with no binary, the function should handle missing dirs gracefully."""
        target = FuzzerTarget(label="//test:fuzzer_bin", name="my_fuzzer")
        run_fuzzer(target, self.tmp_path, fuzzer_time=10, input_timeout=2,
                   rss_limit_mb=512, persistent_corpus_dir=None)
        # No crash since we return early for no_binary


class TestRunFuzzerIntegration(ToolTestCase):
    """Integration tests that run a real (trivial) fuzzer process."""

    @functools.cached_property
    def fake_fuzzer(self):
        """Create a shell script that mimics libFuzzer output."""
        script = self.tmp_path / "fake_fuzzer.sh"
        script.write_text(textwrap.dedent("""\
            #!/bin/bash
            # Mimic libFuzzer output on stderr
            echo "#5	INITED cov: 100 ft: 200 corp: 3/50b exec/s: 0 rss: 30Mb" >&2
            echo "#100	NEW    cov: 150 ft: 300 corp: 5/80b exec/s: 5000 rss: 30Mb" >&2
            echo "#500	NEW    cov: 200 ft: 400 corp: 8/120b exec/s: 10000 rss: 30Mb" >&2
            echo "#1000	REDUCE cov: 200 ft: 400 corp: 8/110b exec/s: 10000 rss: 30Mb" >&2
            echo "stat::number_of_executed_units: 1000" >&2
            echo "stat::peak_rss_mb: 30" >&2
        """))
        script.chmod(0o755)
        return script

    @functools.cached_property
    def crashing_fuzzer(self):
        """Create a shell script that mimics a crashing fuzzer."""
        script = self.tmp_path / "crash_fuzzer.sh"
        script.write_text(textwrap.dedent("""\
            #!/bin/bash
            ARTIFACT_PREFIX=""
            for arg in "$@"; do
                case "$arg" in
                    -artifact_prefix=*) ARTIFACT_PREFIX="${arg#-artifact_prefix=}" ;;
                esac
            done
            echo "#5	INITED cov: 100 ft: 200 corp: 3/50b exec/s: 1000 rss: 30Mb" >&2
            echo "#50	NEW    cov: 150 ft: 300 corp: 5/80b exec/s: 5000 rss: 30Mb" >&2
            # Write a crash artifact
            echo "crash data" > "${ARTIFACT_PREFIX}crash-abc123def456"
            echo "stat::number_of_executed_units: 50" >&2
            exit 77
        """))
        script.chmod(0o755)
        return script

    @functools.cached_property
    def endless_fuzzer(self):
        """Fuzzer that reaches coverage 200 and then prints lines without new coverage forever."""
        script = self.tmp_path / "endless_fuzzer.sh"
        script.write_text(textwrap.dedent("""\
            #!/bin/bash
            echo "#5	INITED cov: 100 ft: 200 corp: 3/50b exec/s: 1000 rss: 30Mb" >&2
            echo "#50	NEW    cov: 200 ft: 400 corp: 8/120b exec/s: 5000 rss: 30Mb" >&2
            while true; do
                echo "#51	REDUCE cov: 200 ft: 400 corp: 8/110b exec/s: 5000 rss: 30Mb" >&2
            done
        """))
        script.chmod(0o755)
        return script

    def step_clock(self) -> None:
        """Replaces the clock. One second passes each time the runner waits for output."""
        now = 1000

        def wait(*arguments):
            nonlocal now
            now += 1
            self.assertLess(now, 1060, "the fuzzer still runs after a minute")
            return select.select(*arguments)

        self.replace("run_continuous_fuzz.select", mock.Mock(select=wait))
        self.replace("run_continuous_fuzz.time", mock.Mock(monotonic=lambda: now))

    def test_basic_run(self):
        output_dir = self.tmp_path / "output"
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="test_fuzzer",
            binary_path=self.fake_fuzzer,
        )
        stats = run_fuzzer(
            target, output_dir, fuzzer_time=10, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=0,
        )
        self.assertEqual(stats.name, "test_fuzzer")
        self.assertEqual(stats.peak_coverage, 200)
        self.assertEqual(stats.peak_features, 400)
        self.assertEqual(stats.corpus_size, 8)
        self.assertEqual(stats.total_execs, 1000)  # From final stats
        self.assertEqual(stats.exit_reason, "completed")
        self.assertEqual(stats.crashes_found, 0)

        # Verify log file was written
        log_file = output_dir / "test_fuzzer" / "fuzzer.log"
        self.assertTrue(log_file.exists(), log_file)
        log_content = log_file.read_text()
        self.assertIn("INITED", log_content)
        self.assertIn("cov: 200", log_content)

    def test_crash_detection(self):
        output_dir = self.tmp_path / "output"
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="crash_fuzzer",
            binary_path=self.crashing_fuzzer,
        )
        stats = run_fuzzer(
            target, output_dir, fuzzer_time=10, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=0,
        )
        self.assertEqual(stats.exit_reason, "crash")
        self.assertEqual(stats.crashes_found, 1)
        self.assertIn("crash-abc123def456", " ".join(map(str, stats.crash_files)))

    def test_plateau_detection(self):
        self.step_clock()
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="plateau_fuzzer",
            binary_path=self.endless_fuzzer,
        )
        stats = run_fuzzer(
            target, self.tmp_path / "output", fuzzer_time=3600, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=30,
        )
        self.assertEqual(stats.exit_reason, "plateau (30s)")
        self.assertEqual(stats.peak_coverage, 200)
        self.assertGreater(stats.duration_secs, 30, "the time counts from the last new coverage")

    def test_global_deadline(self):
        self.step_clock()
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="deadline_fuzzer",
            binary_path=self.endless_fuzzer,
        )
        stats = run_fuzzer(
            target, self.tmp_path / "output", fuzzer_time=3600, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=0,  # Disable plateau
            global_deadline=1030,
        )
        self.assertEqual(stats.exit_reason, "deadline")
        self.assertEqual(stats.duration_secs, 30)

    def test_corpus_seeding(self):
        """Verify corpus files are seeded into the working directory."""
        intree_corpus = self.tmp_path / "intree"
        intree_corpus.mkdir()
        (intree_corpus / "seed_input").write_bytes(b"test input")

        output_dir = self.tmp_path / "output"
        target = FuzzerTarget(
            label="//test:fuzzer_bin", name="seed_fuzzer",
            binary_path=self.fake_fuzzer,
            corpus_dir=intree_corpus,
        )
        run_fuzzer(
            target, output_dir, fuzzer_time=10, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=0,
        )
        # The working corpus should contain the seeded input
        work_corpus = output_dir / "seed_fuzzer" / "corpus"
        self.assertTrue((work_corpus / "seed_input").exists(), work_corpus / "seed_input")

    def test_sets_runfiles_dir_when_runfiles_exist(self):
        """Font fuzzers read runfiles via RUNFILES_DIR; run_fuzzer must set it."""
        fuzzer = self.tmp_path / "font_decoder_fuzzer_bin"
        runfiles_dir = self.tmp_path / "font_decoder_fuzzer_bin.runfiles"
        font_file = runfiles_dir / "donner" / "font.ttf"
        font_file.parent.mkdir(parents=True)
        font_file.write_bytes(b"OTTO")

        fuzzer.write_text(textwrap.dedent("""\
            #!/bin/bash
            if [ -z "${RUNFILES_DIR:-}" ] || [ ! -f "${RUNFILES_DIR}/donner/font.ttf" ]; then
                echo "missing runfiles" >&2
                exit 1
            fi
            echo "#1\tINITED cov: 10 ft: 20 corp: 1/4b exec/s: 100 rss: 10Mb" >&2
            echo "stat::number_of_executed_units: 1" >&2
        """))
        fuzzer.chmod(0o755)

        output_dir = self.tmp_path / "output"
        target = FuzzerTarget(
            label="//donner/svg/text:font_decoder_fuzzer_bin",
            name="font_decoder_fuzzer",
            binary_path=fuzzer,
        )
        stats = run_fuzzer(
            target, output_dir, fuzzer_time=10, input_timeout=2,
            rss_limit_mb=512, persistent_corpus_dir=None,
            plateau_timeout=0,
        )
        self.assertEqual(stats.exit_reason, "completed")
        self.assertEqual(stats.total_execs, 1)


# ============================================================================
# write_run_report
# ============================================================================

class TestWriteRunReport(ToolTestCase):
    def test_writes_valid_json(self):
        stats = [
            FuzzerStats(
                name="fuzzer_a", duration_secs=10.5, total_execs=1000,
                peak_coverage=500, peak_features=800, corpus_size=50,
                execs_per_sec=100, crashes_found=0, crash_files=[],
                exit_reason="completed",
            ),
            FuzzerStats(
                name="fuzzer_b", duration_secs=5.0, total_execs=500,
                peak_coverage=200, peak_features=300, corpus_size=20,
                execs_per_sec=100, crashes_found=1,
                crash_files=["/tmp/crash-abc"],
                exit_reason="crash",
            ),
        ]
        write_run_report(stats, self.tmp_path, total_duration=15.5)

        report_path = self.tmp_path / "run_report.json"
        self.assertTrue(report_path.exists(), report_path)

        with open(report_path) as f:
            report = json.load(f)

        self.assertEqual(report["total_fuzzers"], 2)
        self.assertEqual(report["total_crashes"], 1)
        self.assertLess(abs(report["total_duration_secs"] - 15.5), 0.01)
        self.assertEqual(len(report["fuzzers"]), 2)
        self.assertEqual(report["fuzzers"][0]["name"], "fuzzer_a")
        self.assertEqual(report["fuzzers"][1]["crash_files"], ["/tmp/crash-abc"])
        self.assertIn("timestamp", report)

    def test_empty_stats(self):
        write_run_report([], self.tmp_path, total_duration=0.0)
        with open(self.tmp_path / "run_report.json") as f:
            report = json.load(f)
        self.assertEqual(report["total_fuzzers"], 0)
        self.assertEqual(report["total_crashes"], 0)


# ============================================================================
# print_summary
# ============================================================================

class TestPrintSummary(ToolTestCase):
    def test_no_crashes(self):
        captured = self.capture_output()
        stats = [
            FuzzerStats(name="fuzzer_a", duration_secs=10, total_execs=1000,
                        peak_coverage=500, corpus_size=50, exit_reason="completed"),
        ]
        print_summary(stats, 10.0)
        self.assertIn("FUZZING SUMMARY", captured.out)
        self.assertIn("fuzzer_a", captured.out)
        self.assertIn("No crashes found.", captured.out)

    def test_with_crashes(self):
        captured = self.capture_output()
        stats = [
            FuzzerStats(name="fuzzer_a", duration_secs=5, total_execs=500,
                        peak_coverage=200, crashes_found=2,
                        crash_files=["/tmp/crash-1", "/tmp/crash-2"],
                        exit_reason="crash"),
        ]
        print_summary(stats, 5.0)
        self.assertIn("CRASH(ES) FOUND", captured.out)
        self.assertIn("/tmp/crash-1", captured.out)
        self.assertIn("/tmp/crash-2", captured.out)

    def test_total_row(self):
        captured = self.capture_output()
        stats = [
            FuzzerStats(name="a", total_execs=1000, crashes_found=1),
            FuzzerStats(name="b", total_execs=2000, crashes_found=0),
        ]
        print_summary(stats, 20.0)
        self.assertIn("TOTAL", captured.out)
        self.assertIn("3,000", captured.out)  # Total execs
        self.assertIn("1", captured.out)      # Total crashes


# ============================================================================
# build_targets
# ============================================================================

class TestBuildTargets(ToolTestCase):
    def _check_resolves_binary_paths(self, configuration: str) -> None:
        bin_dir = self.tmp_path / "bazel-bin" / "donner" / "css" / "parser"
        bin_dir.mkdir(parents=True, exist_ok=True)
        (bin_dir / "color_parser_fuzzer_bin").write_bytes(b"fake binary")

        target = FuzzerTarget(
            label="//donner/css/parser:color_parser_fuzzer_bin",
            name="color_parser_fuzzer",
        )

        def fake_build(cmd, **kwargs):
            events_arg = next(a for a in cmd if a.startswith("--build_event_json_file="))
            events_path = Path(events_arg.split("=", 1)[1])
            events_path.write_text(json.dumps({
                "id": {"targetCompleted": {"label": target.label}},
                "completed": {"success": True},
            }) + "\n")
            return mock.Mock(returncode=0)

        with mock.patch("run_continuous_fuzz.subprocess.run", side_effect=fake_build) as mock_run:
            result = build_targets(self.tmp_path, [target], configuration=configuration)

        self.assertTrue(result, f"build_targets({configuration!r}) returned {result!r}, expected True")
        self.assertEqual(target.binary_path, bin_dir / "color_parser_fuzzer_bin")
        cmd = mock_run.call_args[0][0]
        expected_prefix = [
            "bazel", "build", *CONFIGURATIONS[configuration].options, "--config=asan-fuzzer",
        ]
        self.assertEqual(
            cmd[:len(expected_prefix)],
            expected_prefix,
            f"configuration={configuration!r}: got {cmd!r}, expected prefix {expected_prefix!r}",
        )
        for other_name, other_cfg in CONFIGURATIONS.items():
            if other_name != configuration:
                for opt in other_cfg.options:
                    self.assertNotIn(
                        opt, cmd,
                        f"configuration={configuration!r}: unexpected option {opt!r} in {cmd!r}",
                    )

    def test_resolves_binary_paths(self):
        self._check_resolves_binary_paths(DEFAULT_CONFIGURATION)

    def test_resolves_binary_paths_for_text_full(self):
        self._check_resolves_binary_paths("text-full")


# ============================================================================
# FuzzerTarget / FuzzerStats dataclass basics
# ============================================================================

class TestDataclasses(ToolTestCase):
    def test_fuzzer_target_defaults(self):
        t = FuzzerTarget(label="//test:bin", name="test")
        self.assertIsNone(t.binary_path)
        self.assertIsNone(t.corpus_dir)

    def test_fuzzer_stats_defaults(self):
        s = FuzzerStats(name="test")
        self.assertEqual(s.duration_secs, 0.0)
        self.assertEqual(s.total_execs, 0)
        self.assertEqual(s.peak_coverage, 0)
        self.assertEqual(s.crashes_found, 0)
        self.assertEqual(s.crash_files, [])
        self.assertEqual(s.exit_reason, "completed")

    def test_fuzzer_stats_crash_files_not_shared(self):
        """Verify mutable default field doesn't share state between instances."""
        s1 = FuzzerStats(name="a")
        s2 = FuzzerStats(name="b")
        s1.crash_files.append("crash-1")
        self.assertEqual(s2.crash_files, [])


if __name__ == "__main__":
    unittest.main()
