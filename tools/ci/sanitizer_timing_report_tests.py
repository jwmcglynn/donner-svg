"""Unit tests for tools/ci/sanitizer_timing_report.py."""

import json
from pathlib import Path
import tempfile
import unittest

import sanitizer_timing_report as timing


def _bep_line(payload):
    return json.dumps(payload) + "\n"


def _configured_event(label, test_size):
    return {
        "id": {"targetConfigured": {"label": label}},
        "configured": {"targetKind": "cc_test rule", "testSize": test_size},
    }


def _completed_event(label, **completed_fields):
    body = {"success": True, **completed_fields}
    return {
        "id": {"targetCompleted": {"label": label}},
        "completed": body,
    }


def _result_event(
    label,
    *,
    shard=1,
    attempt=1,
    status="PASSED",
    duration_ms=None,
    proto_duration=None,
    cached_locally=False,
    cached_remotely=False,
):
    body = {
        "status": status,
        "cachedLocally": cached_locally,
        "executionInfo": {"cachedRemotely": cached_remotely},
    }
    if duration_ms is not None:
        body["testAttemptDurationMillis"] = duration_ms
    if proto_duration is not None:
        body["testAttemptDuration"] = proto_duration
    return {
        "id": {"testResult": {"label": label, "run": 1, "shard": shard, "attempt": attempt}},
        "testResult": body,
    }


class SanitizerTimingReportTest(unittest.TestCase):
    def test_parse_duration_ms_supports_millis_and_proto_duration(self):
        self.assertEqual(timing.parse_duration_ms({"testAttemptDurationMillis": "42500"}), 42500)
        self.assertEqual(timing.parse_duration_ms({"testAttemptDurationMillis": 1200}), 1200)
        self.assertEqual(timing.parse_duration_ms({"testAttemptDurationMillis": 0}), 0)
        self.assertEqual(timing.parse_duration_ms({"testAttemptDuration": "31.25s"}), 31250)
        self.assertEqual(
            timing.parse_duration_ms(
                {"testAttemptDurationMillis": "0", "testAttemptDuration": "12.5s"}
            ),
            12500,
        )
        self.assertIsNone(timing.parse_duration_ms({}))
        self.assertIsNone(timing.parse_duration_ms({"testAttemptDurationMillis": True}))
        self.assertIsNone(timing.parse_duration_ms({"testAttemptDurationMillis": -5}))
        self.assertIsNone(timing.parse_duration_ms({"testAttemptDuration": "bad"}))

    def test_parse_timeout_seconds_supports_duration_enum_and_numeric_values(self):
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": "300s"}), 300)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": "90.5s"}), 90.5)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": "moderate"}), 300)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": "LONG"}), 900)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": "60"}), 60)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeout": 300}), 300)
        self.assertEqual(timing.parse_timeout_seconds({"testTimeoutSeconds": 900}), 900)
        self.assertEqual(
            timing.parse_timeout_seconds({"testTimeout": "0s", "testTimeoutSeconds": 300}),
            300,
        )
        self.assertIsNone(timing.parse_timeout_seconds({}))
        self.assertIsNone(timing.parse_timeout_seconds({"testTimeout": True}))
        self.assertIsNone(timing.parse_timeout_seconds({"testTimeout": -10}))
        self.assertIsNone(timing.parse_timeout_seconds({"testTimeout": "0s"}))
        self.assertIsNone(timing.parse_timeout_seconds({"testTimeout": "bogus"}))

    def test_uses_effective_completed_test_timeout_over_size_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            diag_dir = Path(tmp) / "diag"
            phase_dir = diag_dir / "asan-main"
            phase_dir.mkdir(parents=True)
            (phase_dir / "bep.json").write_text(
                _bep_line(
                    _configured_event("//donner/svg:open_type_svg_glyph_cache_tests", "SMALL")
                )
                + _bep_line(
                    _completed_event(
                        "//donner/svg:open_type_svg_glyph_cache_tests",
                        testTimeout="moderate",
                    )
                )
                + _bep_line(
                    _completed_event("//donner/svg:size_missing_timeout", testTimeout="300s")
                )
                + _bep_line(
                    _result_event(
                        "//donner/svg:open_type_svg_glyph_cache_tests",
                        duration_ms="45000",
                    )
                )
                + _bep_line(
                    _result_event("//donner/svg:size_missing_timeout", duration_ms="45000")
                ),
                encoding="utf-8",
            )

            phases = timing.collect_timings(diag_dir)
            report, flagged = timing.render_report(phases, threshold=0.5, top_n=10)

            self.assertEqual(flagged, [])
            self.assertEqual(phases[0].unknown_timeout_count, 0)
            self.assertIn(
                "| asan-main | //donner/svg:open_type_svg_glyph_cache_tests "
                "| 1 | 1 | SMALL | 45.0s | 300s | 15.0% | PASSED | no |",
                report,
            )
            self.assertIn(
                "| asan-main | //donner/svg:size_missing_timeout "
                "| 1 | 1 | UNKNOWN | 45.0s | 300s | 15.0% | PASSED | no |",
                report,
            )

    def test_flags_targets_and_shards_at_or_above_threshold_and_counts_cached_gaps(self):
        with tempfile.TemporaryDirectory() as tmp:
            diag_dir = Path(tmp) / "diag"
            main_dir = diag_dir / "asan-main"
            no_leak_dir = diag_dir / "asan-no-leaks"
            main_dir.mkdir(parents=True)
            no_leak_dir.mkdir(parents=True)

            (main_dir / "bep.json").write_text(
                _bep_line(_configured_event("//donner/svg:small_slow", "SMALL"))
                + _bep_line(_configured_event("//donner/svg:small_ok", "SMALL"))
                + _bep_line(_configured_event("//donner/svg:medium_ok", "MEDIUM"))
                + _bep_line(_configured_event("//donner/svg:cached_no_time", "SMALL"))
                + _bep_line(
                    _result_event("//donner/svg:small_slow", shard=2, duration_ms="30000")
                )
                + _bep_line(
                    _result_event("//donner/svg:small_ok", shard=1, proto_duration="29.9s")
                )
                + _bep_line(
                    _result_event("//donner/svg:medium_ok", duration_ms="120000")
                )
                + _bep_line(
                    _result_event("//donner/svg:cached_no_time", cached_remotely=True)
                )
                + _bep_line(
                    _result_event("//donner/svg:unknown_size", duration_ms="55000")
                )
                + _bep_line(
                    _result_event("//donner/svg:halted_no_time", status="INCOMPLETE")
                )
                + '{"id": {"testResult": {"label": "//broken"\n',
                encoding="utf-8",
            )
            (no_leak_dir / "bep.json").write_text(
                _bep_line(_configured_event("//donner/svg/renderer/tests:geode", "SMALL"))
                + _bep_line(
                    _result_event(
                        "//donner/svg/renderer/tests:geode",
                        shard=1,
                        attempt=2,
                        duration_ms="48000",
                    )
                ),
                encoding="utf-8",
            )

            phases = timing.collect_timings(diag_dir)
            report, flagged = timing.render_report(phases, threshold=0.5, top_n=2)

            self.assertEqual(
                [(item.phase, item.label, item.shard, item.attempt) for item in flagged],
                [
                    ("asan-no-leaks", "//donner/svg/renderer/tests:geode", 1, 2),
                    ("asan-main", "//donner/svg:small_slow", 2, 1),
                ],
            )
            self.assertIn("### Flagged (2)", report)
            self.assertIn("80.0%", report)
            self.assertIn("50.0%", report)
            self.assertIn("### Slowest Recorded Tests (top 2)", report)
            self.assertIn("| asan-main | yes | 4 | 1 | 1 | 1 | 1 | 1 |", report)
            self.assertIn("| asan-no-leaks | yes | 1 | 0 | 0 | 0 | 1 | 0 |", report)
            self.assertNotIn("//donner/svg:medium_ok", report.split("### Slowest")[0])

    def test_handles_missing_diagnostics_dir_and_unstarted_phase(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            missing_report, missing_flagged = timing.render_report(
                timing.collect_timings(root / "does-not-exist"), threshold=0.5, top_n=10
            )
            self.assertEqual(missing_flagged, [])
            self.assertIn("No sanitizer phase directories found.", missing_report)

            diag_dir = root / "diag"
            (diag_dir / "asan-no-leaks").mkdir(parents=True)
            report, flagged = timing.render_report(
                timing.collect_timings(diag_dir), threshold=0.5, top_n=10
            )
            self.assertEqual(flagged, [])
            self.assertIn("No recorded sanitizer test reached 50% of its timeout.", report)
            self.assertIn("| asan-no-leaks | missing | 0 | 0 | 0 | 0 | 0 | 0 |", report)

    def test_cli_writes_output_appends_step_summary_and_supports_fail_on_warning(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            diag_dir = root / "diag"
            phase_dir = diag_dir / "asan-main"
            phase_dir.mkdir(parents=True)
            (phase_dir / "bep.json").write_text(
                _bep_line(_configured_event("//donner/base:slow_tests", "SMALL"))
                + _bep_line(_result_event("//donner/base:slow_tests", duration_ms="45000")),
                encoding="utf-8",
            )
            output = root / "out" / "timing-report.md"
            summary = root / "summary.md"
            summary.write_text("# Existing\n", encoding="utf-8")

            exit_report = timing.main(
                [
                    "--diagnostics-dir",
                    str(diag_dir),
                    "--output",
                    str(output),
                    "--step-summary",
                    str(summary),
                ]
            )
            self.assertEqual(exit_report, 0)
            self.assertTrue(output.is_file())
            self.assertIn("//donner/base:slow_tests", output.read_text(encoding="utf-8"))
            summary_text = summary.read_text(encoding="utf-8")
            self.assertTrue(
                summary_text.startswith("# Existing\n\n## Sanitizer Test Timing Report")
            )

            exit_fail = timing.main(
                [
                    "--diagnostics-dir",
                    str(diag_dir),
                    "--threshold",
                    "0.5",
                    "--fail-on-warning",
                ]
            )
            self.assertEqual(exit_fail, 1)


if __name__ == "__main__":
    unittest.main()
