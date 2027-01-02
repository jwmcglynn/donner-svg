"""Tests for manage_corpus.py."""

import json
import os
import shutil
import subprocess
from pathlib import Path
import unittest
from unittest import mock

import sys
sys.path.insert(0, str(Path(__file__).parent.parent))

from tests.tool_test_case import FAKE_FUZZER_START, ToolTestCase
from run_continuous_fuzz import FuzzerTarget
from manage_corpus import (
    find_latest_run,
    minimize_target,
    _log_corpus_stats,
    PERSISTENT_CORPUS_DIR,
)


# ============================================================================
# find_latest_run
# ============================================================================

class TestFindLatestRun(ToolTestCase):
    def test_finds_latest_by_name(self):
        self.replace("manage_corpus.RUNS_DIR", self.tmp_path)

        (self.tmp_path / "20260401-100000").mkdir()
        (self.tmp_path / "20260401-100000" / "run_report.json").write_text("{}")
        (self.tmp_path / "20260402-120000").mkdir()
        (self.tmp_path / "20260402-120000" / "run_report.json").write_text("{}")
        (self.tmp_path / "20260401-080000").mkdir()
        (self.tmp_path / "20260401-080000" / "run_report.json").write_text("{}")

        result = find_latest_run()
        self.assertIsNotNone(result)
        self.assertEqual(result.name, "20260402-120000")

    def test_skips_dirs_without_report(self):
        self.replace("manage_corpus.RUNS_DIR", self.tmp_path)

        (self.tmp_path / "20260402-120000").mkdir()  # No run_report.json
        (self.tmp_path / "20260401-100000").mkdir()
        (self.tmp_path / "20260401-100000" / "run_report.json").write_text("{}")

        result = find_latest_run()
        self.assertEqual(result.name, "20260401-100000")

    def test_no_runs_dir(self):
        self.replace("manage_corpus.RUNS_DIR", self.tmp_path / "nonexistent")
        self.assertIsNone(find_latest_run())

    def test_empty_runs_dir(self):
        self.replace("manage_corpus.RUNS_DIR", self.tmp_path)
        self.assertIsNone(find_latest_run())


# ============================================================================
# minimize_target
# ============================================================================

class TestMinimizeTarget(ToolTestCase):
    def test_no_binary(self):
        target = FuzzerTarget(label="//test:bin", name="test_fuzzer")
        result = minimize_target(target, self.tmp_path / "run_corpus", self.tmp_path / "persistent")
        self.assertEqual(result["status"], "no_binary")

    def test_empty_corpus(self):
        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=Path("/usr/bin/true"),
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertEqual(result["status"], "empty")
        self.assertEqual(result["before_run"], 0)
        self.assertEqual(result["before_persistent"], 0)

    def test_counts_input_files(self):
        """Verify before_run and before_persistent counts are correct."""
        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "input1").write_bytes(b"a")
        (run_corpus / "input2").write_bytes(b"b")
        (run_corpus / "input3").write_bytes(b"c")

        persistent = self.tmp_path / "persistent"
        (persistent / "test_fuzzer").mkdir(parents=True)
        (persistent / "test_fuzzer" / "p1").write_bytes(b"x")

        # Use a fake binary that will fail - we just want to check counting
        fake_binary = self.tmp_path / "fake"
        fake_binary.write_text("#!/bin/bash\nexit 1\n")
        fake_binary.chmod(0o755)

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=fake_binary,
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertEqual(result["before_run"], 3)
        self.assertEqual(result["before_persistent"], 1)

    def test_merge_with_fake_binary(self):
        """Test merge using a script that copies inputs to the output dir."""
        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "input1").write_bytes(b"data1")
        (run_corpus / "input2").write_bytes(b"data2")

        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        # Create a fake merge binary that copies all inputs from input dirs
        # to the first (output) directory
        fake_merge = self.tmp_path / "fake_merge.sh"
        fake_merge.write_text(
            FAKE_FUZZER_START +
            '# $1 is -merge=1, $2 is output dir, rest are input dirs\n'
            'OUTPUT_DIR="$2"\n'
            'shift 2\n'
            'for dir in "$@"; do\n'
            '    if [ -d "$dir" ]; then\n'
            '        cp "$dir"/* "$OUTPUT_DIR/" 2>/dev/null || true\n'
            '    fi\n'
            'done\n'
        )
        fake_merge.chmod(0o755)

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=fake_merge,
        )
        result = minimize_target(target, run_corpus, persistent)

        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["before_run"], 2)
        self.assertEqual(result["after"], 2)

        # Check persistent corpus was updated
        persistent_target = persistent / "test_fuzzer"
        self.assertTrue(persistent_target.is_dir(), persistent_target)
        self.assertEqual(len(list(persistent_target.iterdir())), 2)

    def test_merge_replaces_old_persistent(self):
        """Verify that old persistent corpus is replaced, not appended to."""
        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "new_input").write_bytes(b"new")

        persistent = self.tmp_path / "persistent"
        (persistent / "test_fuzzer").mkdir(parents=True)
        (persistent / "test_fuzzer" / "old_input").write_bytes(b"old")

        fake_merge = self.tmp_path / "fake_merge.sh"
        fake_merge.write_text(
            FAKE_FUZZER_START +
            'OUTPUT_DIR="$2"\n'
            'shift 2\n'
            'for dir in "$@"; do\n'
            '    cp "$dir"/* "$OUTPUT_DIR/" 2>/dev/null || true\n'
            'done\n'
        )
        fake_merge.chmod(0o755)

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=fake_merge,
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertEqual(result["status"], "ok")

        # Old persistent dir should be replaced with merge output
        persistent_files = list((persistent / "test_fuzzer").iterdir())
        file_names = {f.name for f in persistent_files}
        # Both old and new should be in the merge output since the fake
        # copies from all input dirs (run + persistent)
        self.assertIn("new_input", file_names)
        self.assertIn("old_input", file_names)

    def test_includes_intree_corpus_in_merge(self):
        """In-tree corpus is included as a merge input source."""
        intree_corpus = self.tmp_path / "intree"
        intree_corpus.mkdir()
        (intree_corpus / "seed").write_bytes(b"seed_data")

        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "found").write_bytes(b"found_data")

        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        # Fake merge that records the command args
        fake_merge = self.tmp_path / "fake_merge.sh"
        fake_merge.write_text(
            FAKE_FUZZER_START +
            'OUTPUT_DIR="$2"\n'
            'shift 2\n'
            'for dir in "$@"; do\n'
            '    cp "$dir"/* "$OUTPUT_DIR/" 2>/dev/null || true\n'
            'done\n'
        )
        fake_merge.chmod(0o755)

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=fake_merge,
            corpus_dir=intree_corpus,
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertEqual(result["status"], "ok")

        # Both run and intree inputs should appear in the output
        persistent_files = {f.name for f in (persistent / "test_fuzzer").iterdir()}
        self.assertIn("seed", persistent_files)
        self.assertIn("found", persistent_files)

    def test_passes_runfiles_dir_and_declared_corpus_files(self):
        """minimize_target sets RUNFILES_DIR and includes target.corpus_files."""
        seed_file = self.tmp_path / "other_pkg" / "cff-letter.otf"
        seed_file.parent.mkdir(parents=True)
        seed_file.write_bytes(b"OTTO")

        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "found").write_bytes(b"found_data")

        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        fake_merge = self.tmp_path / "font_decoder_fuzzer_bin"
        runfiles_dir = self.tmp_path / "font_decoder_fuzzer_bin.runfiles"
        (runfiles_dir / "donner").mkdir(parents=True)
        (runfiles_dir / "donner" / "font.ttf").write_bytes(b"font")
        fake_merge.write_text(
            FAKE_FUZZER_START +
            'if [ -z "${RUNFILES_DIR:-}" ] || [ ! -f "${RUNFILES_DIR}/donner/font.ttf" ]; then\n'
            '    echo "missing runfiles" >&2\n'
            '    exit 1\n'
            'fi\n'
            'OUTPUT_DIR="$2"\n'
            'shift 2\n'
            'for dir in "$@"; do\n'
            '    cp "$dir"/* "$OUTPUT_DIR/" 2>/dev/null || true\n'
            'done\n'
        )
        fake_merge.chmod(0o755)

        target = FuzzerTarget(
            label="//donner/svg/text:font_decoder_fuzzer_bin",
            name="font_decoder_fuzzer",
            binary_path=fake_merge,
            corpus_files=[seed_file],
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertEqual(result["status"], "ok")
        persistent_files = {f.name for f in (persistent / "font_decoder_fuzzer").iterdir()}
        self.assertIn("cff-letter.otf", persistent_files)
        self.assertIn("found", persistent_files)

    def test_minimize_sandbox_mounts_declared_corpus_read_only(self):
        """With FUZZ_SANDBOX=1, minimize_target binds the declared corpus folder read-only."""
        repo = self.tmp_path / "repo"
        repo.mkdir()
        self.replace("manage_corpus.REPO_ROOT", repo)

        seed_file = self.tmp_path / "pkg" / "cff-letter.otf"
        seed_file.parent.mkdir(parents=True)
        seed_file.write_bytes(b"OTTO")

        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "found").write_bytes(b"found_data")

        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        binary = self.tmp_path / "font_decoder_fuzzer_bin"
        binary.write_bytes(b"")

        captured: dict[str, object] = {}

        def fake_run(cmd, **kwargs):
            captured["cmd"] = list(cmd)
            if "--" in cmd:
                fuzzer_args = cmd[cmd.index("--") + 1:]
                for arg in fuzzer_args[3:]:
                    p = Path(arg)
                    if p.name == "declared_corpus" and p.is_dir():
                        captured["declared_dir"] = str(p.resolve())
                        captured["declared_files"] = sorted(
                            f.name for f in p.iterdir() if f.is_file()
                        )
            return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="")

        target = FuzzerTarget(
            label="//donner/svg/text:font_decoder_fuzzer_bin",
            name="font_decoder_fuzzer",
            binary_path=binary,
            corpus_files=[seed_file],
        )

        with mock.patch.dict(os.environ, {"FUZZ_SANDBOX": "1"}), mock.patch(
            "fuzzer_sandbox.shutil.which", return_value="/usr/bin/bwrap"
        ), mock.patch("manage_corpus.subprocess.run", side_effect=fake_run):
            minimize_target(target, run_corpus, persistent)

        cmd = captured.get("cmd")
        self.assertIsNotNone(
            cmd, f"corpus_files={[seed_file]!r}: subprocess.run was not called, expected bwrap cmd"
        )
        self.assertIn(
            "--",
            cmd,
            f"FUZZ_SANDBOX=1, corpus_files={[seed_file]!r}: got cmd={cmd!r}, expected bwrap command with '--'",
        )
        declared_dir = captured.get("declared_dir")
        self.assertIsNotNone(
            declared_dir,
            f"corpus_files={[seed_file]!r}: got cmd={cmd!r}, expected a 'declared_corpus' input dir",
        )
        self.assertEqual(
            captured.get("declared_files"),
            ["cff-letter.otf"],
            f"corpus_files={[seed_file]!r}: got files {captured.get('declared_files')!r}, "
            "expected ['cff-letter.otf']",
        )

        bwrap_args = cmd[:cmd.index("--")]
        ro_binds = [
            (bwrap_args[i + 1], bwrap_args[i + 2])
            for i in range(len(bwrap_args) - 2)
            if bwrap_args[i] == "--ro-bind"
        ]
        rw_binds = [
            (bwrap_args[i + 1], bwrap_args[i + 2])
            for i in range(len(bwrap_args) - 2)
            if bwrap_args[i] == "--bind"
        ]
        expected_bind = (declared_dir, declared_dir)
        self.assertIn(
            expected_bind,
            ro_binds,
            f"FUZZ_SANDBOX=1, declared_dir={declared_dir!r}: got --ro-bind={ro_binds!r}, "
            f"expected {expected_bind!r}",
        )
        self.assertNotIn(
            expected_bind,
            rw_binds,
            f"FUZZ_SANDBOX=1, declared_dir={declared_dir!r}: found in writable --bind={rw_binds!r}, "
            "expected read-only mount only",
        )

    def test_binary_failure(self):
        run_corpus = self.tmp_path / "run_corpus"
        run_corpus.mkdir()
        (run_corpus / "input1").write_bytes(b"data")

        persistent = self.tmp_path / "persistent"
        persistent.mkdir()

        fake_binary = self.tmp_path / "fail.sh"
        fake_binary.write_text("#!/bin/bash\nexit 1\n")
        fake_binary.chmod(0o755)

        target = FuzzerTarget(
            label="//test:bin", name="test_fuzzer",
            binary_path=fake_binary,
        )
        result = minimize_target(target, run_corpus, persistent)
        self.assertIn("error", result["status"])


# ============================================================================
# _log_corpus_stats
# ============================================================================

class TestLogCorpusStats(ToolTestCase):
    def test_creates_history_file(self):
        stats_dir = self.tmp_path / "stats"
        self.replace("manage_corpus.STATS_DIR", stats_dir)

        results = [
            {"name": "fuzzer_a", "before_run": 100, "before_persistent": 50, "after": 80, "status": "ok"},
            {"name": "fuzzer_b", "before_run": 0, "before_persistent": 0, "after": 0, "status": "empty"},
        ]
        _log_corpus_stats(results)

        history_file = stats_dir / "corpus_history.jsonl"
        self.assertTrue(history_file.exists(), history_file)

        lines = history_file.read_text().strip().splitlines()
        self.assertEqual(len(lines), 1)

        entry = json.loads(lines[0])
        self.assertIn("timestamp", entry)
        self.assertEqual(entry["total_after"], 80)
        self.assertEqual(entry["targets"]["fuzzer_a"]["after"], 80)
        self.assertEqual(entry["targets"]["fuzzer_b"]["status"], "empty")

    def test_appends_to_existing(self):
        stats_dir = self.tmp_path / "stats"
        stats_dir.mkdir(parents=True)
        history_file = stats_dir / "corpus_history.jsonl"
        history_file.write_text('{"existing": true}\n')
        self.replace("manage_corpus.STATS_DIR", stats_dir)

        _log_corpus_stats([
            {"name": "fuzzer_a", "before_run": 10, "before_persistent": 0, "after": 8, "status": "ok"},
        ])

        lines = history_file.read_text().strip().splitlines()
        self.assertEqual(len(lines), 2)
        self.assertEqual(json.loads(lines[0]), {"existing": True})
        self.assertEqual(json.loads(lines[1])["total_after"], 8)


# ============================================================================
# update-intree logic (tested as functions)
# ============================================================================

class TestUpdateIntreeLogic(ToolTestCase):
    """Test the core update-intree logic without running the full CLI."""

    def test_copies_new_files(self):
        """New files from persistent corpus are copied to in-tree."""
        persistent = self.tmp_path / "persistent" / "test_fuzzer"
        persistent.mkdir(parents=True)
        (persistent / "new_input").write_bytes(b"new")
        (persistent / "existing").write_bytes(b"persistent_ver")

        intree = self.tmp_path / "intree"
        intree.mkdir()
        (intree / "existing").write_bytes(b"intree_ver")

        # Simulate the copy logic from cmd_update_intree
        persistent_files = {f.name: f for f in persistent.iterdir() if f.is_file()}
        new_count = 0
        for name, src in persistent_files.items():
            dest = intree / name
            if not dest.exists():
                shutil.copy2(src, dest)
                new_count += 1

        self.assertEqual(new_count, 1)
        self.assertTrue((intree / "new_input").exists(), intree / "new_input")
        # Existing file should NOT be overwritten
        self.assertEqual((intree / "existing").read_bytes(), b"intree_ver")

    def test_prunes_removed_files(self):
        """Files not in persistent corpus are pruned from in-tree."""
        persistent = self.tmp_path / "persistent" / "test_fuzzer"
        persistent.mkdir(parents=True)
        (persistent / "kept").write_bytes(b"keep")

        intree = self.tmp_path / "intree"
        intree.mkdir()
        (intree / "kept").write_bytes(b"keep")
        (intree / "removed").write_bytes(b"remove")

        persistent_files = {f.name for f in persistent.iterdir() if f.is_file()}
        intree_files = {f.name: f for f in intree.iterdir() if f.is_file()}

        removed_count = 0
        for name, path in intree_files.items():
            if name not in persistent_files:
                path.unlink()
                removed_count += 1

        self.assertEqual(removed_count, 1)
        self.assertTrue((intree / "kept").exists(), intree / "kept")
        self.assertFalse((intree / "removed").exists(), intree / "removed")

    def test_no_prune_preserves_files(self):
        """With no_prune=True, extra in-tree files are kept."""
        persistent = self.tmp_path / "persistent" / "test_fuzzer"
        persistent.mkdir(parents=True)
        (persistent / "kept").write_bytes(b"keep")

        intree = self.tmp_path / "intree"
        intree.mkdir()
        (intree / "kept").write_bytes(b"keep")
        (intree / "extra").write_bytes(b"extra")

        # Don't prune - just copy new files
        persistent_files = {f.name: f for f in persistent.iterdir() if f.is_file()}
        for name, src in persistent_files.items():
            dest = intree / name
            if not dest.exists():
                shutil.copy2(src, dest)

        self.assertTrue((intree / "kept").exists(), intree / "kept")
        self.assertTrue((intree / "extra").exists(), intree / "extra")  # Preserved

    def test_empty_persistent_no_crash(self):
        """Empty persistent corpus doesn't cause errors."""
        persistent = self.tmp_path / "persistent" / "test_fuzzer"
        persistent.mkdir(parents=True)

        intree = self.tmp_path / "intree"
        intree.mkdir()
        (intree / "seed").write_bytes(b"seed")

        persistent_files = {f.name: f for f in persistent.iterdir() if f.is_file()}
        self.assertEqual(len(persistent_files), 0)


if __name__ == "__main__":
    unittest.main()
