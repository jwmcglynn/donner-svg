"""Tests for dashboard.py."""

import json
from pathlib import Path
import unittest

import sys
sys.path.insert(0, str(Path(__file__).parent.parent))

from tests.tool_test_case import ToolTestCase
from dashboard import (
    format_duration,
    load_corpus_history,
    load_known_crashes,
    load_run_reports,
    print_coverage_trends,
    print_crash_history,
    print_health_summary,
    print_run_summary,
)


# ============================================================================
# format_duration
# ============================================================================

class TestFormatDuration(ToolTestCase):
    def test_seconds(self):
        self.assertEqual(format_duration(45), "45s")

    def test_minutes(self):
        self.assertEqual(format_duration(125), "2m5s")

    def test_hours(self):
        self.assertEqual(format_duration(3725), "1h2m")

    def test_zero(self):
        self.assertEqual(format_duration(0), "0s")

    def test_exact_minute(self):
        self.assertEqual(format_duration(60), "1m0s")


# ============================================================================
# load_run_reports
# ============================================================================

class TestLoadRunReports(ToolTestCase):
    def test_loads_reports(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path)

        for name in ["20260401-100000", "20260402-120000"]:
            d = self.tmp_path / name
            d.mkdir()
            (d / "run_report.json").write_text(json.dumps({
                "total_fuzzers": 16,
                "total_crashes": 0,
                "total_duration_secs": 900,
                "fuzzers": [],
            }))

        reports = load_run_reports(max_runs=10)
        self.assertEqual(len(reports), 2)
        self.assertEqual(reports[0]["_name"], "20260402-120000")  # Most recent first

    def test_respects_max_runs(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path)

        for i in range(5):
            d = self.tmp_path / f"2026040{i}-100000"
            d.mkdir()
            (d / "run_report.json").write_text(json.dumps({
                "total_fuzzers": 1, "fuzzers": [],
            }))

        reports = load_run_reports(max_runs=2)
        self.assertEqual(len(reports), 2)

    def test_empty_dir(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path)
        self.assertEqual(load_run_reports(), [])

    def test_missing_dir(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path / "nonexistent")
        self.assertEqual(load_run_reports(), [])

    def test_skips_dirs_without_report(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path)
        (self.tmp_path / "20260401-100000").mkdir()  # No report
        d = self.tmp_path / "20260402-120000"
        d.mkdir()
        (d / "run_report.json").write_text('{"fuzzers": []}')

        reports = load_run_reports()
        self.assertEqual(len(reports), 1)


# ============================================================================
# load_corpus_history
# ============================================================================

class TestLoadCorpusHistory(ToolTestCase):
    def test_loads_entries(self):
        stats_dir = self.tmp_path / "stats"
        stats_dir.mkdir()
        self.replace("dashboard.STATS_DIR", stats_dir)

        history_file = stats_dir / "corpus_history.jsonl"
        history_file.write_text(
            '{"timestamp": "2026-04-06T20:00:00Z", "total_after": 100}\n'
            '{"timestamp": "2026-04-07T01:00:00Z", "total_after": 200}\n'
        )

        entries = load_corpus_history()
        self.assertEqual(len(entries), 2)
        self.assertEqual(entries[0]["total_after"], 100)
        self.assertEqual(entries[1]["total_after"], 200)

    def test_missing_file(self):
        self.replace("dashboard.STATS_DIR", self.tmp_path)
        self.assertEqual(load_corpus_history(), [])


# ============================================================================
# load_known_crashes
# ============================================================================

class TestLoadKnownCrashes(ToolTestCase):
    def test_loads_crashes(self):
        crashes_file = self.tmp_path / "known_crashes.json"
        crashes_file.write_text('{"sig123": {"fuzzer": "test"}}')
        self.replace("dashboard.KNOWN_CRASHES_FILE", crashes_file)

        crashes = load_known_crashes()
        self.assertIn("sig123", crashes)

    def test_missing_file(self):
        self.replace("dashboard.KNOWN_CRASHES_FILE", self.tmp_path / "none.json")
        self.assertEqual(load_known_crashes(), {})


# ============================================================================
# Display functions (smoke tests - verify they don't crash)
# ============================================================================

class TestDisplayFunctions(ToolTestCase):
    SAMPLE_REPORTS = [
        {
            "_name": "20260407-013513",
            "_dir": "/tmp/run1",
            "total_duration_secs": 1023,
            "total_fuzzers": 16,
            "total_crashes": 0,
            "fuzzers": [
                {"name": "svg_parser_fuzzer", "total_execs": 43748,
                 "peak_coverage": 43033, "exit_reason": "completed"},
                {"name": "number_parser_fuzzer", "total_execs": 6473195,
                 "peak_coverage": 793, "exit_reason": "plateau (120s)"},
            ],
        },
        {
            "_name": "20260406-203045",
            "_dir": "/tmp/run2",
            "total_duration_secs": 901,
            "total_fuzzers": 16,
            "total_crashes": 1,
            "fuzzers": [
                {"name": "svg_parser_fuzzer", "total_execs": 47501,
                 "peak_coverage": 42293, "exit_reason": "deadline"},
                {"name": "number_parser_fuzzer", "total_execs": 6124294,
                 "peak_coverage": 793, "exit_reason": "plateau (121s)"},
            ],
        },
    ]

    def test_print_run_summary(self):
        captured = self.capture_output()
        print_run_summary(self.SAMPLE_REPORTS)
        out = captured.out
        self.assertIn("RECENT FUZZING RUNS", out)
        self.assertIn("20260407-013513", out)
        self.assertIn("20260406-203045", out)

    def test_run_names_keep_the_columns_in_line(self):
        captured = self.capture_output()
        print_run_summary([{**self.SAMPLE_REPORTS[0], "_name": name}
                           for name in ("20260407-013513-default", "20260406-203045")])
        table = [line for line in captured.out.splitlines() if line.startswith(("Run ", "2026"))]
        self.assertEqual([len(line) for line in table], [len(table[0])] * 3, captured.out)

    def test_print_run_summary_empty(self):
        captured = self.capture_output()
        print_run_summary([])
        self.assertIn("No fuzzing runs", captured.out)

    def test_coverage_columns_have_the_time_of_their_run(self):
        """Newest first, named as the trigger names them, and one as the runner does."""
        names = ["20260407-013513-geode", "20260407-011502-default", "20260406-203045"]
        captured = self.capture_output()
        print_coverage_trends([{**self.SAMPLE_REPORTS[0], "_name": name} for name in names])
        header = next(line for line in captured.out.splitlines() if line.startswith("Fuzzer"))
        self.assertEqual(header.split(), ["Fuzzer", "203045", "011502", "013513"])

    def test_print_coverage_trends(self):
        captured = self.capture_output()
        print_coverage_trends(self.SAMPLE_REPORTS)
        out = captured.out
        self.assertIn("COVERAGE TRENDS", out)
        self.assertIn("svg_parser_fuzzer", out)
        self.assertIn("43,033", out)

    def test_print_crash_history_empty(self):
        captured = self.capture_output()
        print_crash_history({})
        self.assertIn("No known crashes", captured.out)

    def test_print_crash_history_with_data(self):
        captured = self.capture_output()
        crashes = {
            "abc123": {
                "fuzzer": "test_fuzzer",
                "crash_type": "crash",
                "date": "2026-04-07T00:00:00Z",
                "issue_url": "https://github.com/test/1",
            }
        }
        print_crash_history(crashes)
        out = captured.out
        self.assertIn("KNOWN CRASHES", out)
        self.assertIn("test_fuzzer", out)

    def test_print_health_summary(self):
        captured = self.capture_output()
        print_health_summary(self.SAMPLE_REPORTS, {})
        out = captured.out
        self.assertIn("HEALTH CHECK", out)
        self.assertNotIn("14,684,260", out)  # That's from real data, not sample
        self.assertIn("Known crashes", out)

    def test_print_health_summary_empty(self):
        captured = self.capture_output()
        print_health_summary([], {})
        # Should not crash
        self.assertEqual(captured.out, "")


if __name__ == "__main__":
    unittest.main()
