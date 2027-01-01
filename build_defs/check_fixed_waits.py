#!/usr/bin/env python3
"""Rejects fixed waits in tests: sleeps, short time limits, render delays and "networkidle".

A test that waits for a time instead of a state is slow on a fast machine and fails on a loaded
one. This check finds the fixed waits in all test sources and compares the number in each file with
two tables:

  ALLOWED  Waits that stay, each with its reason: the wait is the thing under test, a person's
           input at a real speed, or a guard that ends a hang.
  BACKLOG  Waits from before this check that somebody still has to replace. It may only shrink. A
           number that grew since the base commit fails, and so does a new file.

The change that removes a wait also lowers the number, or the check fails. A new wait fails also
under a number that is too high.

A change fails only for what it did itself. Two changes that are right by themselves can leave a
wrong number on main:
  - Too high: each removes a wait from one file and lowers the number from 3 to 2. Git merges them
    without a conflict.
  - Too low: one adds a wait, and merges with a lint result from before this check or before a
    change of its patterns.
That is a note for later changes, and on main (--mismatch-is-note).

Usage: python3 build_defs/check_fixed_waits.py --base-ref COMMIT [--mismatch-is-note]
Run it from the repository root. tools/lint.sh passes the commit that it compares complexity and
comments with, and the Lint workflow passes the base of the tested merge. A base that cannot be read
is an error.

It does not find:
  - a wait behind a function of the test, such as `settle(200)`, where only the function counts;
  - a time limit behind a name, `wait_for(kStuck)` or `wait_for(lock, timeout, ...)`, because most
    of these names are guards that only end a hang;
  - a loop that spins, yields or runs frames until a clock has passed;
  - a timer with an arrow function, `setTimeout(() => ...)`, which is often a deadline;
  - a wait in measuring programs (see _MEASURING) and in product code.
"""

import argparse
import ast
import collections
import os
import re
import subprocess
import sys

_OWN_PATH = "build_defs/check_fixed_waits.py"

_INPUT_PACE = "Input at the speed of a person; the pause is part of the gesture."
_HUNG_CHILD = "A stand-in program that hangs, so the test can stop it."

# path: (number of fixed waits, why they stay)
ALLOWED = {
    "build_defs/fuzzer_soak_tests.sh": (2, _HUNG_CHILD),
    "donner/base/tasks/tests/Parker_tests.cc": (
        1, "A guard that wakes stalled threads again and again until the test ends."),
    "donner/base/tasks/tests/SchedulerTestUtils.h": (
        1, "Random pauses of at most 9 us that shuffle the order of the threads."),
    "donner/base/tests/GtestTimeoutMainHangFixture.cc": (
        2, "The hang that the watchdog has to end."),
    "donner/base/tests/Mutex_tests.cc": (
        1, "The time limit of the condition variable is under test."),
    "donner/base/tests/StallGuard.h": (3, "The polling loop that all other tests use."),
    "donner/base/tests/gtest_timeout_main_watchdog_tests.sh": (
        1, "A guard that kills a hung child."),
    "donner/editor/tests/EditorWindowOffscreenTarget_tests.cc": (
        1, "GPU work that is slower than the limit under test."),
    "donner/editor/tests/RenderWorkerInline_tests.cc": (
        1, "Uses up the idle budget. Without it, later work that ignores the budget passes."),
    "donner/editor/wasm/tests/browser-watchdog.mjs": (
        1, "Polls for the end of a process group, which sends no event."),
    "donner/editor/wasm/tests/canvas-capture-fault.ts": (1, _INPUT_PACE),
    "donner/editor/wasm/tests/drag-input-stream.mjs": (2, _INPUT_PACE),
    "donner/editor/wasm/tests/gesture-streams.ts": (3, _INPUT_PACE),
    "donner/editor/wasm/tests/safari-geode-regression.mjs": (
        9, "Pauses in gestures, two polling loops, and time for Safari to fail at teardown."),
    "donner/editor/wasm/tests/smoke.spec.ts": (
        3, "Two faults of a known length, and the pace of a pointer gesture."),
    "donner/svg/renderer/tests/RendererGeode_tests.cc": (
        1, "A guard below the limit of the GPU wait that it has to interrupt."),
    "donner/svg/renderer/wasm/renderer-resources.spec.mjs": (
        1, "A timer of 0 ms: one turn of the event loop."),
    "tools/browser_flake_hunt_tests.py": (1, _HUNG_CHILD),
    "tools/ci/lane_stall_guard_tests.py": (3, _HUNG_CHILD),
    "tools/ci_macos_remote_shadow_tests.py": (
        6, "Stand-in programs that hang, or print progress until they are interrupted."),
    "tools/ci_runtime_workflow_tests.py": (
        1, "A stand-in program that polls a file, which sends no event."),
    "tools/generate_build_report_tests.py": (
        1, "A command that outlasts the progress interval under test."),
    "tools/mcp-servers/editor-control/editor_control_gl_readback_tests.py": (
        1, "Wakes each second to check the deadline of a read."),
    "tools/mcp-servers/editor-control/EditorControlSession_tests.cc": (
        1, "Keeps a cancelled render running. Without it, a replay that does not wait passes."),
    "tools/native_delivery_tests.py": (1, _HUNG_CHILD),
    "tools/py_test_sharding_tests.py": (1, _HUNG_CHILD),
    "tools/svg_suite/ProcessRenderer_tests.cc": (1, _HUNG_CHILD),
}

# path: number of fixed waits that still need a replacement. Only lower these numbers.
BACKLOG = {
    "donner/base/tasks/tests/DefaultTaskScheduler_tests.cc": 1,
    "donner/base/tasks/tests/Parker_tests.cc": 1,
    "donner/base/tasks/tests/SchedulerTestUtils.h": 1,
    "donner/base/tasks/tests/TaskRecord_tests.cc": 1,
    "donner/base/tasks/wasm/ParkerFutexProbe.cc": 1,
    "donner/editor/tests/EditorApp_tests.cc": 2,
    "donner/editor/tests/EditorLayerStress_tests.cc": 2,
    "donner/editor/tests/EditorShellCanvas_tests.cc": 10,
    "donner/editor/tests/EditorShellDocument_tests.cc": 3,
    "donner/editor/tests/EditorShellPaint_tests.cc": 1,
    "donner/editor/tests/EditorShellPanels_tests.cc": 10,
    "donner/editor/tests/EditorShellTestFixture.cc": 3,
    "donner/editor/tests/EditorShellTools_tests.cc": 7,
    "donner/editor/tests/EditorShell_tests.cc": 12,
    "donner/editor/tests/EditorWindow_tests.cc": 8,
    "donner/editor/tests/FilterDragReproTestUtils.cc": 1,
    "donner/editor/tests/RenderCoordinator_tests.cc": 4,
    "donner/editor/tests/RenderWorkerCoordinator_tests.cc": 5,
    "donner/editor/tests/RnrReplay_tests.cc": 1,
    "donner/editor/tests/SampleThumbnailAsync_tests.cc": 2,
    "donner/editor/tests/ShapeTool_tests.cc": 1,
    "donner/editor/tests/StructuredEditingStress_tests.cc": 1,
    "donner/editor/tests/TextToOutlines_tests.cc": 1,
    "donner/editor/tests/TextTool_tests.cc": 1,
    "donner/editor/wasm/EditorSchedulerProbe.cc": 1,
    "donner/editor/wasm/tests/browser-presentation-regression.spec.ts": 8,
    "donner/editor/wasm/tests/browser-watchdog.spec.mjs": 7,
    "donner/editor/wasm/tests/composited-drag-invariants.spec.ts": 8,
    "donner/editor/wasm/tests/composited-probe-evidence.mjs": 1,
    "donner/editor/wasm/tests/drag-input-stream.mjs": 1,
    "donner/editor/wasm/tests/gesture-streams.ts": 3,
    "donner/editor/wasm/tests/jspi-capability.spec.ts": 1,
    "donner/editor/wasm/tests/remote-webserver.spec.mjs": 1,
    "donner/editor/wasm/tests/safari-driver-capability.spec.mjs": 1,
    "donner/editor/wasm/tests/safari-geode-regression.mjs": 2,
    "donner/editor/wasm/tests/smoke.spec.ts": 11,
    "donner/editor/wasm/tests/static-host-isolation.spec.ts": 1,
    "donner/gpu/metal/tests/MetalSerialWait_tests.cc": 1,
    "donner/gpu/metal/tests/MetalSurface_tests.mm": 1,
    "donner/gpu/metal/tests/MetalTextureRegistration_tests.cc": 1,
    "donner/gpu/metal/tests/MetalWorkingSet_tests.mm": 1,
    "donner/gpu/vulkan/tests/VulkanSurface_tests.cc": 5,
    "donner/gpu/vulkan/tests/VulkanTextureRegistration_tests.cc": 1,
    "donner/gpu/vulkan/tests/VulkanUploadTeardown_tests.cc": 3,
    "donner/svg/compositor/CompositorController_tests.cc": 2,
    "donner/svg/renderer/geode/tests/GeodeDevice_tests.cc": 3,
    "donner/svg/renderer/geode/tests/GeodeSnapshotReadback_tests.cc": 1,
    "donner/svg/renderer/tests/RendererDrawAccess_tests.cc": 1,
    "donner/svg/renderer/tests/RendererGeode_tests.cc": 1,
    "donner/svg/renderer/tests/RendererSnapshot_tests.cc": 3,
    "donner/svg/tests/SVGDocumentConcurrency_tests.cc": 1,
    "donner/svg/tool/DonnerSvgTool_tests.cc": 2,
    "examples/svg_viewer_test.mjs": 2,
    "tools/cmake/gen_cmakelists_test.py": 1,
    "tools/fuzzing/tests/test_run_continuous_fuzz.py": 4,
    "tools/mcp-servers/editor-control/EditorControlSession_tests.cc": 1,
}

_CPP = (".cc", ".h", ".cpp", ".hpp", ".mm")
_JS = (".cjs", ".html", ".js", ".mjs", ".ts", ".tsx")
_PYTHON = (".py",)
_SHELL = (".sh",)
_TEST_PATH = re.compile(
    r"(?:^|/)(?:tests?|testing|artifact_tests)/|_tests?\.\w+$|_fuzzer\.\w+$|TestUtils\.\w+$"
    r"|Probe\.cc$|\.spec\.\w+$"
)
# These programs measure times. The time budgets for tests do not apply to them.
_MEASURING = re.compile(r"\.perf\.ts$|/frame-budget-harness\.mjs$")
_EXCLUDED = re.compile(r"(?:^|/)(?:third_party|node_modules|testdata)/")
# Its examples are fixed waits.
_OWN_TESTS = "build_defs/check_fixed_waits_tests.py"

_DURATION = (
    r"(?:(?:std::chrono::)?(?:milli|micro)?seconds\(\s*[1-9][\d']*\s*\)|\b[1-9][\d']*(?:ms|us|s)\b)"
)
_USE_STATE = (
    "Wait for the state with WaitUntil() or PollUntil() from donner/base/tests/StallGuard.h, or "
    "give the code a clock that the test moves."
)
_USE_GUARD = "End the wait with HangGuard().deadline() from donner/base/tests/StallGuard.h."
_USE_HOLD = (
    "Hold the work until the test releases it: use kUnelapsedDelay from "
    "donner/editor/tests/AsyncTestPolling.h and cancel it at the right moment."
)
_USE_PAGE_STATE = (
    "Wait for the state with expect.poll(), a locator assertion or page.waitForFunction()."
)
_USE_EVENT = (
    "Wait for an event, a line of output or the end of the process, or give the code a clock that "
    "the test moves."
)

# `words`: every match of `pattern` has one of them. Looking for a word first is much faster than
# the pattern, and most files have none.
_Kind = collections.namedtuple("_Kind", "name words pattern advice")
_RULES = (
    (_CPP, (
        _Kind("sleep", ("sleep", "poll"), re.compile(
            r"\b(?:sleep_for|sleep_until|usleep|nanosleep|(?<![\w:.>])sleep)\s*\((?!\s*\))"
            r"|\bpoll\s*\(\s*nullptr\s*,\s*0\s*,"), _USE_STATE),
        _Kind("short time limit", ("wait_",), re.compile(
            r"\bwait_(?:for|until)\s*\([^;{]*?" + _DURATION), _USE_GUARD),
        _Kind("delay in the code under test", ("Delay", "configureMockForCaching"), re.compile(
            r"\b(?:set\w*Delay\w*ForTesting|BeginDelayedRender|configureMockForCaching)"
            r"\s*\([^;{]*?" + _DURATION), _USE_HOLD),
        _Kind("short deadline", ("now()",), re.compile(
            r"\bnow\(\)\s*\+\s*(?:std::chrono::)?(?:milli|micro)seconds\(\s*[1-9]"), _USE_GUARD),
    )),
    (_JS, (
        _Kind("sleep", ("Timeout", "pause"), re.compile(
            r"\.waitForTimeout\s*\("
            r"|(?<![\w.])setTimeout\s*\(\s*(?:resolve|r|done|finish|move|next)\s*[,)]"
            r"|\btype:\s*[\"']pause[\"']"), _USE_PAGE_STATE),
        _Kind("network idle", ("networkidle",), re.compile(
            r"[\"']networkidle[\"']"), _USE_PAGE_STATE),
    )),
    (_PYTHON, (
        _Kind("sleep", ("sleep", "Event()"), re.compile(
            r"\b(?:time|asyncio)\.sleep\s*\(|\bEvent\(\)\.wait\("), _USE_EVENT),
        _Kind("sleep in a script", ("sleep",), re.compile(
            r"(?:^|\bexec |\bdo |[;&|(] *|[\"'] *)[ \t]*\bsleep +[\d$]", re.MULTILINE), _USE_EVENT),
        _Kind("short time limit", ("wait", "select"), re.compile(
            r"\.wait\(\s*(?:timeout\s*=\s*)?0?\.\d|\bselect\.select\([^)]*0?\.\d+\)"), _USE_EVENT),
    )),
    (_SHELL, (
        _Kind("sleep", ("sleep",), re.compile(
            r"(?:^|\bexec |\bdo |[;&|(] *)[ \t]*\bsleep +[\d\"$]", re.MULTILINE), _USE_EVENT),
    )),
)
_SOURCE_SUFFIXES = _CPP + _JS + _PYTHON + _SHELL

# Whichever starts first wins, so a comment marker inside a literal is text.
_C_LEXEME_PATTERN = (
    r"//[^\n]*|/\*.*?(?:\*/|\Z)"
    r'|R"(?P<delimiter>[^()\\\s"]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|(?<!\w)'(?:\\.|[^'\\\n])*'"
)
_C_LEXEME = re.compile(_C_LEXEME_PATTERN, re.DOTALL)
# A template literal inside the ${} of another one ends the outer one too early.
_JS_LEXEME = re.compile(_C_LEXEME_PATTERN + r"|`(?:\\.|[^`\\])*`", re.DOTALL)
_HASH_COMMENT_LINE = re.compile(r"^[ \t]*#[^\n]*", re.MULTILINE)

FixedWait = collections.namedtuple("FixedWait", "line kind advice text")


def is_checked(path):
    """True for a test source that this check reads, by its repository-relative path."""
    return bool(
        path.endswith(_SOURCE_SUFFIXES)
        and _TEST_PATH.search(path)
        and not _MEASURING.search(path)
        and not _EXCLUDED.search(path)
        and path != _OWN_TESTS
    )


def _blank(match):
    return re.sub(r"[^\n]", " ", match.group(0))


def _blank_comments(path, source):
    """Blanks the comments and keeps every line. Literals stay, because they can hold a script."""
    if path.endswith(_PYTHON + _SHELL):
        return _HASH_COMMENT_LINE.sub(_blank, source)
    return (_JS_LEXEME if path.endswith(_JS) else _C_LEXEME).sub(
        lambda match: _blank(match) if match.group(0).startswith("/") else match.group(0), source
    )


def find_fixed_waits(path, source):
    """The fixed waits of one file in line order. Two of one kind on a line count as one."""
    kinds = [kind for suffixes, rules in _RULES if path.endswith(suffixes) for kind in rules
             if any(word in source for word in kind.words)]
    if not any(kind.pattern.search(source) for kind in kinds):
        return []
    code = _blank_comments(path, source)
    lines = source.split("\n")
    found = {}
    for kind in kinds:
        for match in kind.pattern.finditer(code):
            line = code.count("\n", 0, match.start()) + 1
            text = " ".join(lines[line - 1].split())
            found[line, kind.name] = FixedWait(line, kind.name, kind.advice, text)
    return [found[key] for key in sorted(found)]


def _git(*args):
    return subprocess.run(["git", *args], check=False, capture_output=True)


def _source_files():
    """Tracked files, and new files that are not ignored, so a test is checked before its commit."""
    listed = _git("ls-files", "-z", "--cached", "--others", "--exclude-standard")
    if listed.returncode:
        raise SystemExit("ERROR: git ls-files failed: " + listed.stderr.decode().strip())
    paths = {os.fsdecode(path) for path in listed.stdout.split(b"\0") if path}
    return sorted(path for path in paths if is_checked(path) and os.path.isfile(path)
                  and not os.path.islink(path))


def _table_problems(found):
    """Entries that are malformed."""
    problems = []
    for path in sorted(set(ALLOWED) | set(BACKLOG)):
        allowed, reason = ALLOWED.get(path, (None, "none needed"))
        if 0 in (allowed, BACKLOG.get(path)):
            problems.append(f"{path}: the number in {_OWN_PATH} is 0; remove the entry")
        if not reason.strip():
            problems.append(f"{path}: the entry in ALLOWED needs a reason")
    return problems


def _check_files(found, base, mismatch_is_note):
    """(problem, note) for each entry that names no test source; one of the two is None."""
    results = []
    for path in sorted((set(ALLOWED) | set(BACKLOG)) - set(found)):
        message = (f"{path}: listed in {_OWN_PATH}, but there is no such test source; "
                   "remove the entry or move it to the new path")
        is_note = mismatch_is_note or (base and base.was_listed_without_file(path))
        results.append((None, message) if is_note else (message, None))
    return results


def _plural(number):
    return f"{number} fixed wait" + ("" if number == 1 else "s")


def _listing(headline, path, waits):
    """`headline`, the place of each wait, and what to use instead."""
    lines = [headline]
    lines.extend(f"  {path}:{wait.line}: {wait.kind}: {wait.text}" for wait in waits)
    lines.extend("    " + advice for advice in sorted({wait.advice for wait in waits}))
    return "\n".join(lines)


def _too_high(path, number, expected):
    table = "BACKLOG" if path in BACKLOG else "ALLOWED"
    return (f"{path}: {_plural(number)}, but {_OWN_PATH} lists {expected}\n"
            f"    Lower the number of this file in {table} by {expected - number}, and "
            "remove the entry at 0.")


def _table_of(source, name):
    """{path: number} of the table `name` in an earlier version of this file."""
    for node in ast.parse(source).body:
        if isinstance(node, ast.Assign) and ast.unparse(node.targets[0]) == name:
            values = [value.elts[0] if isinstance(value, ast.Tuple) else value
                      for value in node.value.values]
            return {ast.literal_eval(key): ast.literal_eval(value)
                    for key, value in zip(node.value.keys, values)}
    raise ValueError(f"it has no {name} table")


class _Base:
    """The tables and the tests at the commit that the change is compared with."""

    def __init__(self, ref, source):
        self.ref = ref
        self._allowed = _table_of(source, "ALLOWED")
        self._backlog = _table_of(source, "BACKLOG")
        self._renames = {}
        self._changed = set()
        listed = _git("ls-tree", "-r", "-z", "--name-only", ref)
        if listed.returncode:
            raise ValueError(listed.stderr.decode().strip())
        self._files = {os.fsdecode(path) for path in listed.stdout.split(b"\0") if path}
        diff = _git("diff", "--name-status", "--find-renames", "-z", ref, "--")
        if diff.returncode:
            raise ValueError(diff.stderr.decode().strip())
        fields = iter(os.fsdecode(field) for field in diff.stdout.split(b"\0"))
        for status in fields:
            if status.startswith("R"):
                before = next(fields)
                self._renames[next(fields)] = before
            elif status:
                self._changed.add(next(fields))

    def _path(self, path):
        return self._renames.get(path, path)

    def allowed(self, path):
        return self._allowed.get(self._path(path), 0)

    def backlog(self, path):
        return self._backlog.get(self._path(path), 0)

    def count(self, path, number):
        """The fixed waits of this file at the base. `number` is the count now."""
        if self._path(path) not in self._files:
            return 0
        if path not in self._changed and path not in self._renames:
            return number
        shown = _git("show", f"{self.ref}:{self._path(path)}")
        if shown.returncode:
            raise SystemExit(f"ERROR: cannot read {self._path(path)} at {self.ref}: "
                             + shown.stderr.decode().strip())
        return len(find_fixed_waits(path, shown.stdout.decode(errors="replace")))

    def was_listed_without_file(self, path):
        return path not in self._files and (path in self._allowed or path in self._backlog)


def _read_base(ref):
    """The base, None if this check did not exist there; exits if it cannot be read."""
    resolved = _git("rev-parse", "--verify", "--quiet", "--end-of-options", ref + "^{tree}")
    if resolved.returncode:
        raise SystemExit(f"ERROR: cannot compare the backlog of fixed waits: no commit '{ref}'. "
                         "Fetch it, or name another one with DONNER_LINT_BASE_REF.")
    listed = _git("ls-tree", "--name-only", resolved.stdout.decode().strip(), "--", _OWN_PATH)
    if listed.returncode == 0 and not listed.stdout:
        return None
    shown = _git("show", f"{ref}:{_OWN_PATH}")
    try:
        if shown.returncode:
            raise ValueError(shown.stderr.decode().strip())
        return _Base(ref, shown.stdout.decode())
    except (AttributeError, SyntaxError, ValueError) as error:
        raise SystemExit("ERROR: cannot compare the backlog of fixed waits: cannot read "
                         f"{_OWN_PATH} at {ref}: {error}") from error


def _check_count(path, waits, base, mismatch_is_note):
    """(problem, note) about the number of fixed waits of one file; each can be None."""
    number = len(waits)
    allowed = ALLOWED.get(path, (0, ""))[0]
    expected = allowed + BACKLOG.get(path, 0)
    # How far the number in the tables was off before this change, and the waits that it adds.
    mismatch_before = added = 0
    if base:
        before = base.count(path, number)
        mismatch_before = before - base.allowed(path) - base.backlog(path)
        added = number - before - max(0, allowed - base.allowed(path))

    if number > expected:
        message = _listing(f"{path}: {_plural(number)}, but {_OWN_PATH} allows {expected}",
                           path, waits)
        is_problem = number - expected > max(0, mismatch_before)
        if not is_problem or mismatch_is_note:
            message += ("\n    Replace the wait that is too many. The number in BACKLOG may not "
                        "grow.")
    elif added > 0 and BACKLOG.get(path, 0) <= base.backlog(path):  # Or see _growth_problems().
        # The listed number was too high, so it does not show the new wait.
        message = _listing(f"{path}: {_plural(number)}, but {before} at {base.ref}", path, waits)
        is_problem = True
    elif number < expected:
        message = _too_high(path, number, expected)
        is_problem = expected - number > max(0, -mismatch_before)
    else:
        return None, None
    return (message, None) if is_problem and not mismatch_is_note else (None, message)


def _growth_problems(base):
    """Entries of BACKLOG that grew or are new since the base. A renamed file keeps its number."""
    return [f"{path}: BACKLOG may only shrink, but this number grew from {base.backlog(path)} to "
            f"{number} since {base.ref}. Replace the new wait."
            for path, number in sorted(BACKLOG.items()) if number > base.backlog(path)]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base-ref", required=True, help="commit to compare with")
    parser.add_argument("--mismatch-is-note", action="store_true",
                        help="a number in the tables that does not fit its file never fails; for "
                             "runs on main")
    args = parser.parse_args(argv)

    base = _read_base(args.base_ref)
    found = {}
    for path in _source_files():
        with open(path, encoding="utf-8", errors="replace") as file:
            found[path] = find_fixed_waits(path, file.read())
    results = _check_files(found, base, args.mismatch_is_note)
    results += [_check_count(path, found[path], base, args.mismatch_is_note) for path in found]
    problems = _table_problems(found) + [problem for problem, _ in results if problem]
    problems += _growth_problems(base) if base else []
    for problem in problems:
        print(problem)
    for _, note in results:
        if note:
            print("NOTE: " + note)
    if not base:
        print(f"NOTE: {args.base_ref} has no {_OWN_PATH}. The backlog was NOT compared with an "
              "earlier one.")
    if problems:
        print(f"\n{len(problems)} problem(s). Tests must not wait for a fixed time; see AGENTS.md.")
        return 1
    print(f"OK: {len(found)} test sources, {sum(BACKLOG.values())} fixed waits in the backlog.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
