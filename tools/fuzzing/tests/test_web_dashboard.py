"""Tests for web_dashboard.py."""

import fcntl
import functools
import json
import os
import re
import threading
import time
import urllib.request
from pathlib import Path
import unittest
from unittest import mock

import sys
sys.path.insert(0, str(Path(__file__).parent.parent))

from tests.tool_test_case import ToolTestCase
from web_dashboard import (
    DashboardHandler,
    get_trigger_status,
    get_latest_trigger_log,
    render_page,
    render_health,
    render_runs_table,
    render_coverage_trends,
    render_corpus_history,
    render_crashes,
    render_log,
    render_status_badge,
)


# ============================================================================
# render_status_badge
# ============================================================================

class TestRenderStatusBadge(ToolTestCase):
    def test_running(self):
        badge = render_status_badge(True)
        self.assertIn("running", badge.lower())
        self.assertIn("FUZZING", badge)

    def test_idle(self):
        badge = render_status_badge(False)
        self.assertIn("idle", badge.lower())
        self.assertIn("IDLE", badge)


# ============================================================================
# get_trigger_status
# ============================================================================

class TestGetTriggerStatus(ToolTestCase):
    def test_no_state_files(self):
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        status = get_trigger_status()
        self.assertIsNone(status["last_run_time"])
        self.assertIsNone(status["last_run_commit"])
        self.assertIs(status["is_running"], False)

    def test_with_timestamp(self):
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        (self.tmp_path / "last_run_timestamp").write_text("1775520000")
        status = get_trigger_status()
        self.assertIsNotNone(status["last_run_time"])
        self.assertIn("UTC", status["last_run_time"])

    def test_with_commit(self):
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        (self.tmp_path / "last_run_commit").write_text("abcdef1234567890")
        status = get_trigger_status()
        self.assertEqual(status["last_run_commit"], "abcdef123456")

    def test_idle_when_nobody_holds_the_lock(self):
        """The file stays after a run, and an older trigger left its process ID in it."""
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        for content in ("", str(os.getpid())):
            with self.subTest(content=content):
                (self.tmp_path / "trigger.lock").write_text(content)
                self.assertIs(get_trigger_status()["is_running"], False)

    def test_running_while_the_lock_is_held(self):
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        with open(self.tmp_path / "trigger.lock", "w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertIs(get_trigger_status()["is_running"], True)
        self.assertIs(get_trigger_status()["is_running"], False)


# ============================================================================
# get_latest_trigger_log
# ============================================================================

class TestGetLatestTriggerLog(ToolTestCase):
    def test_reads_latest_log(self):
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path)
        (self.tmp_path / "20260406-100000.log").write_text("old log")
        (self.tmp_path / "20260407-120000.log").write_text("new log\nline 2")

        log = get_latest_trigger_log()
        self.assertIn("new log", log)

    def test_no_logs(self):
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path)
        self.assertIn("no trigger logs", get_latest_trigger_log())

    def test_missing_dir(self):
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path / "nope")
        self.assertIn("no trigger logs", get_latest_trigger_log())

    def test_respects_max_lines(self):
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path)
        lines = [f"line {i}" for i in range(100)]
        (self.tmp_path / "test.log").write_text("\n".join(lines))

        log = get_latest_trigger_log(max_lines=5)
        self.assertEqual(log.count("\n"), 4)  # 5 lines = 4 newlines


# ============================================================================
# HTML render functions
# ============================================================================

SAMPLE_REPORTS = [
    {
        "_name": "20260407-013513",
        "_dir": "/tmp/run1",
        "total_duration_secs": 1023,
        "total_fuzzers": 16,
        "total_crashes": 0,
        "fuzzers": [
            {"name": "svg_parser_fuzzer", "total_execs": 43748,
             "peak_coverage": 43033, "exit_reason": "deadline"},
            {"name": "number_parser_fuzzer", "total_execs": 6473195,
             "peak_coverage": 793, "exit_reason": "plateau (120s)"},
        ],
    },
]

SAMPLE_TRIGGER = {
    "last_run_time": "2026-04-07 01:35:13 UTC",
    "last_run_commit": "0ecb26ecbecb",
    "is_running": False,
}


class TestRenderHealth(ToolTestCase):
    def test_with_data(self):
        html = render_health(SAMPLE_REPORTS, {}, SAMPLE_TRIGGER)
        self.assertIn("Status", html)
        self.assertIn("16", html)  # fuzzers count
        self.assertIn("0ecb26ecbecb", html)

    def test_no_reports(self):
        html = render_health([], {}, SAMPLE_TRIGGER)
        self.assertIn("No runs yet", html)

    def test_with_crashes(self):
        crashes = {"sig1": {}, "sig2": {}}
        html = render_health(SAMPLE_REPORTS, crashes, SAMPLE_TRIGGER)
        self.assertIn("2", html)  # crash count


class TestRenderRunsTable(ToolTestCase):
    def test_renders_rows(self):
        html = render_runs_table(SAMPLE_REPORTS)
        self.assertIn("20260407-013513", html)
        self.assertIn("Recent Runs", html)

    def test_empty(self):
        self.assertEqual(render_runs_table([]), "")


class TestRenderCoverageTrends(ToolTestCase):
    def test_renders_fuzzer_names(self):
        html = render_coverage_trends(SAMPLE_REPORTS)
        self.assertIn("svg_parser_fuzzer", html)
        self.assertIn("number_parser_fuzzer", html)
        self.assertIn("43,033", html)

    def test_empty(self):
        self.assertEqual(render_coverage_trends([]), "")

    def test_columns_have_the_time_and_configuration_of_their_run(self):
        """Newest first, named as the trigger names them, and one as the runner does."""
        names = ["20260407-013513-geode", "20260407-011502-default", "20260406-203045"]
        html = render_coverage_trends([{**SAMPLE_REPORTS[0], "_name": name} for name in names])
        self.assertEqual(re.findall("<th>(.*?)</th>", html),
                         ["Fuzzer", "203045", "011502", "013513 geode"])


class TestRenderCorpusHistory(ToolTestCase):
    def test_renders_entries(self):
        history = [
            {"timestamp": "2026-04-06T20:00:00Z", "total_after": 9259},
            {"timestamp": "2026-04-07T01:58:40Z", "total_after": 10451},
        ]
        html = render_corpus_history(history)
        self.assertIn("9,259", html)
        self.assertIn("10,451", html)

    def test_empty(self):
        self.assertEqual(render_corpus_history([]), "")


class TestRenderCrashes(ToolTestCase):
    def test_no_crashes(self):
        html = render_crashes({})
        self.assertIn("No crashes", html)

    def test_with_crashes(self):
        crashes = {
            "abc123": {
                "fuzzer": "svg_parser_fuzzer",
                "crash_type": "crash",
                "top_frame": "donner::Parser::parse()",
                "date": "2026-04-07T00:00:00Z",
                "issue_url": "https://github.com/test/issues/1",
            }
        }
        html = render_crashes(crashes)
        self.assertIn("svg_parser_fuzzer", html)
        self.assertIn("abc123", html)
        self.assertIn("https://github.com/test/issues/1", html)


class TestRenderLog(ToolTestCase):
    def test_escapes_html(self):
        html = render_log("<script>alert('xss')</script>")
        self.assertNotIn("<script>", html)
        self.assertIn("&lt;script&gt;", html)


# ============================================================================
# Full page render
# ============================================================================

class TestRenderPage(ToolTestCase):
    def test_produces_valid_html(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path / "runs")
        self.replace("dashboard.STATS_DIR", self.tmp_path / "stats")
        self.replace("dashboard.KNOWN_CRASHES_FILE", self.tmp_path / "crashes.json")
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path / "logs")

        html = render_page()
        self.assertIn("<!DOCTYPE html>", html)
        self.assertIn("Donner Fuzzing Dashboard", html)
        self.assertIn("</html>", html)

    def test_auto_refresh(self):
        self.replace("dashboard.RUNS_DIR", self.tmp_path / "runs")
        self.replace("dashboard.STATS_DIR", self.tmp_path / "stats")
        self.replace("dashboard.KNOWN_CRASHES_FILE", self.tmp_path / "crashes.json")
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path / "logs")

        html = render_page()
        self.assertIn('http-equiv="refresh"', html)


# ============================================================================
# HTTP handler (integration)
# ============================================================================

class TestHTTPHandler(ToolTestCase):
    @functools.cached_property
    def server(self):
        """Start a test server on a random port."""
        from http.server import HTTPServer

        self.replace("dashboard.RUNS_DIR", self.tmp_path / "runs")
        self.replace("dashboard.STATS_DIR", self.tmp_path / "stats")
        self.replace("dashboard.KNOWN_CRASHES_FILE", self.tmp_path / "crashes.json")
        self.replace("web_dashboard.STATE_DIR", self.tmp_path)
        self.replace("web_dashboard.TRIGGER_LOGS_DIR", self.tmp_path / "logs")

        httpd = HTTPServer(("127.0.0.1", 0), DashboardHandler)
        port = httpd.server_address[1]
        thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(httpd.server_close)
        self.addCleanup(httpd.shutdown)
        return f"http://127.0.0.1:{port}"

    def test_index_returns_html(self):
        resp = urllib.request.urlopen(f"{self.server}/")
        self.assertEqual(resp.status, 200)
        self.assertIn("text/html", resp.headers["Content-Type"])
        body = resp.read().decode()
        self.assertIn("Donner Fuzzing Dashboard", body)

    def test_api_returns_json(self):
        resp = urllib.request.urlopen(f"{self.server}/api/status")
        self.assertEqual(resp.status, 200)
        self.assertIn("application/json", resp.headers["Content-Type"])
        data = json.loads(resp.read())
        self.assertIn("trigger", data)
        self.assertIn("runs", data)
        self.assertIn("known_crashes", data)

    def test_404(self):
        with self.assertRaises(urllib.error.HTTPError) as raised:
            urllib.request.urlopen(f"{self.server}/nonexistent")
        raised.exception.close()
        self.assertEqual(raised.exception.code, 404)


if __name__ == "__main__":
    unittest.main()
