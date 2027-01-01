#!/usr/bin/env python3
"""Crash confirmation and reporting for Donner continuous fuzzing.

Replays the crash inputs of a run twice, recognizes crashes that were reported before, and files
one GitHub issue for each new crash through the `gh` CLI. Whatever is not confirmed, or must not be
published, stays on this machine and is listed with the reason.

Usage:
    # Confirm the crashes of the latest run and print the issues without filing them:
    python3 tools/fuzzing/crash_reporter.py report --latest --dry-run

    # Confirm and file the crashes of one run. Filing needs the sandbox:
    FUZZ_SANDBOX=1 python3 tools/fuzzing/crash_reporter.py report \
        --run-dir=~/.donner-fuzz/runs/20260406-203045

    # Show known crashes:
    python3 tools/fuzzing/crash_reporter.py list
"""

import argparse
import base64
import hashlib
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import urllib.request
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Optional

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fuzzer_sandbox import (
    fuzzer_command,
    fuzzer_environment,
    sandbox_enabled,
    symbolizer_path,
)
from run_continuous_fuzz import (
    DEFAULT_CONFIGURATION,
    REPO_ROOT,
    STATE_DIR,
    FuzzerTarget,
    build_command,
    build_targets,
    discover_targets,
    file_sha256,
    run_configuration,
    source_revision,
)
from manage_corpus import find_latest_run


KNOWN_CRASHES_FILE = STATE_DIR / "known_crashes.json"
CONFIG_FILE = STATE_DIR / "config.json"

REPO = "jwmcglynn/donner-svg"
MAX_ISSUES_PER_RUN = 5
# An issue body holds at most 65,536 characters, and base64 adds a third to the input.
MAX_PUBLISHED_INPUT_BYTES = 24 * 1024
# A submission without an answer may have reached GitHub. Later runs see the issue in the list.
PENDING_TIMEOUT = timedelta(hours=1)
SIGNATURE_FRAMES = 5

REPORT_START_RE = re.compile(
    r"ERROR: (?:AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer|libFuzzer):"
    r"|: runtime error: ")
FRAME_RE = re.compile(r"#(\d+)\s+0x[0-9a-f]+\s+in\s+(.+)")
# What follows the function: a source path, or "(binary+0x12) (BuildId: ...)".
FRAME_LOCATION_RE = re.compile(r"\s+(?:/|\(\S+\+0x|[\w.+/-]+:\d+)")
FUZZ_ENTRY_POINT = "LLVMFuzzerTestOneInput"

# Functions that report or start a crash. They are on the stack of unrelated crashes too.
IGNORED_FUNCTIONS = {
    "abort", "calloc", "free", "gsignal", "main", "malloc", "raise", "realloc", "_start",
}
IGNORED_FUNCTION_PREFIXES = (
    "__asan_",
    "__assert_fail",
    "__clang_call_terminate",
    "__cxa_",
    "__gnu_cxx::__verbose_terminate_handler",
    "__GI_",
    "__interceptor_",
    "__libc_start_",
    "__lsan_",
    "__pthread_kill",
    "__restore_rt",
    "__sanitizer_",
    "__ubsan_",
    "_sigtramp",
    "fuzzer::",
    "operator delete",
    "operator new",
    "pthread_kill",
    "std::__terminate",
    "std::terminate",
)

# The first word of a sanitizer's report, where it does not name the fault by itself.
FAULT_NAMES = {
    "attempting": "bad-free",
    "allocator": "out-of-memory",
    "deadly": "deadly-signal",
    "detected": "memory-leak",
    "fuzz": "fuzz-target-exited",
    "requested": "allocation-size-too-big",
}


# ---------------------------------------------------------------------------
# Data types
# ---------------------------------------------------------------------------

class CrashInfo:
    """Information about a single crash."""
    def __init__(self):
        self.fuzzer_name: str = ""
        self.fuzzer_label: str = ""
        self.crash_file: Path = Path()
        self.crash_type: str = "unknown"  # crash, timeout, oom, leak
        self.signal: str = ""
        self.stack_frames: list[str] = []
        self.signature: str = ""
        self.commit: str = ""
        self.configuration: str = DEFAULT_CONFIGURATION
        self.binary_sha256: str = ""
        self.input_bytes: bytes = b""
        # The input crashed the same binary twice in the same way.
        self.confirmed: bool = False
        # Both replays ran in the sandbox.
        self.isolated: bool = False

    @property
    def top_frame(self) -> str:
        return self.stack_frames[0] if self.stack_frames else "unknown"


# ---------------------------------------------------------------------------
# Stack trace parsing
# ---------------------------------------------------------------------------

def classify_crash_type(filename: str) -> str:
    """Classify crash type from the artifact filename."""
    name = Path(filename).name
    if name.startswith("crash-"):
        return "crash"
    elif name.startswith("timeout-"):
        return "timeout"
    elif name.startswith("oom-"):
        return "oom"
    elif name.startswith("leak-"):
        return "leak"
    return "unknown"


def function_name(frame: str) -> str:
    """The qualified name without arguments, which can differ between builds and hosts."""
    protected = frame.replace("(anonymous namespace)", "{anonymous}")
    protected = protected.replace("operator()", "operator{call}")
    name = protected.split("(", 1)[0].strip()
    return name.replace("{anonymous}", "(anonymous namespace)").replace("{call}", "()")


def _is_ignored(function: str) -> bool:
    name = function_name(function)
    return name in IGNORED_FUNCTIONS or name.startswith(IGNORED_FUNCTION_PREFIXES)


def _read_frame(line: str, frames: list[str], stack_done: bool) -> bool:
    """Add the function of a stack frame to `frames`. Returns whether the first stack is over."""
    match = FRAME_RE.match(line.strip())
    stack_done = stack_done or bool(match and frames and match.group(1) == "0")
    if not match or stack_done:
        return stack_done
    function = FRAME_LOCATION_RE.split(match.group(2), maxsplit=1)[0]
    if function.startswith(FUZZ_ENTRY_POINT):
        # Below the entry point there is only libFuzzer. A check in the fuzzer itself has no
        # other function to name.
        if not frames:
            frames.append(function)
        return True
    if not _is_ignored(function):
        frames.append(function)
    return False


def parse_stack_trace(stderr: str) -> tuple[str, list[str], str]:
    """Parse the first sanitizer or libFuzzer report in a fuzzer's stderr.

    Returns (trace, frames, signal): the lines of the report, the functions of its first stack that
    belong to the crash, and the line that names the fault. A report can hold more stacks, for
    example of the allocation, and libFuzzer can print a second report. Neither counts.
    """
    trace_lines = []
    frames = []
    signal = ""
    stack_done = False
    for line in stderr.splitlines():
        if not frames and REPORT_START_RE.search(line):
            signal = line.strip()
        elif not signal:
            continue
        trace_lines.append(line)
        if "SUMMARY:" in line:
            break
        stack_done = _read_frame(line, frames, stack_done)
    return "\n".join(trace_lines), frames, signal


def fault_name(signal: str) -> str:
    """The kind of fault, for example "heap-buffer-overflow". Empty if it is not known."""
    if ": runtime error: " in signal:
        return "undefined-behavior"
    match = re.search(r"(?:Sanitizer|libFuzzer): ([A-Za-z][A-Za-z-]*)", signal)
    return FAULT_NAMES.get(match.group(1), match.group(1)) if match else ""


def published_frames(frames: list[str]) -> list[str]:
    """The function names that identify the crash. They hold no path, address or value."""
    names = [function_name(frame)[:180] for frame in frames]
    return [name for name in names
            if re.fullmatch(r"[\w:<>,~*&()+ .=!\[\]{}$'-]+", name)][:SIGNATURE_FRAMES]


def compute_signature(frames: list[str], top_n: int = SIGNATURE_FRAMES) -> str:
    """Compute a deduplication signature from the top N stack frames."""
    sig_input = "\n".join(frames[:top_n])
    return hashlib.sha256(sig_input.encode()).hexdigest()[:16]


def crash_signature(label: str, fault: str, frames: list[str]) -> str:
    """Identifies a crash across runs, inputs and, for a crash in the library, across fuzzers."""
    in_library = frames[0].startswith("donner::")
    return compute_signature([fault, *([] if in_library else [label]), *frames],
                             top_n=SIGNATURE_FRAMES + 2)


# ---------------------------------------------------------------------------
# Crash reproduction
# ---------------------------------------------------------------------------

def reproduce_crash(binary_path: Path, crash_file: Path, timeout: int = 30) -> str:
    """Replay one input and return its stderr, or nothing if the fuzzer accepts the input."""
    try:
        command = fuzzer_command(
            binary_path, ["-runs=1", "-timeout=10", "-rss_limit_mb=2048", crash_file],
            repo=REPO_ROOT, read_only=[crash_file.parent])
        with tempfile.TemporaryFile() as stderr:
            proc = subprocess.run(
                command, env=fuzzer_environment(binary_path), stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL, stderr=stderr, timeout=timeout)
            if proc.returncode == 0:
                return ""
            stderr.seek(0)
            return stderr.read(256 * 1024).decode("utf-8", errors="replace")
    except subprocess.TimeoutExpired:
        return "(reproduction timed out)"
    except (OSError, RuntimeError) as e:
        return f"(reproduction failed: {e})"


# ---------------------------------------------------------------------------
# Known crashes ledger
# ---------------------------------------------------------------------------

def load_known_crashes() -> dict:
    """Load the known crashes ledger. Maps signature -> issue info."""
    if KNOWN_CRASHES_FILE.exists():
        with open(KNOWN_CRASHES_FILE) as f:
            return json.load(f)
    return {}


def save_known_crashes(crashes: dict) -> None:
    """Save the known crashes ledger. An interrupted write leaves the old one."""
    KNOWN_CRASHES_FILE.parent.mkdir(parents=True, exist_ok=True)
    staged = KNOWN_CRASHES_FILE.with_name(KNOWN_CRASHES_FILE.name + ".new")
    with open(staged, "w") as f:
        json.dump(crashes, f, indent=2)
        f.flush()
        os.fsync(f.fileno())
    os.replace(staged, KNOWN_CRASHES_FILE)


# ---------------------------------------------------------------------------
# GitHub issues
# ---------------------------------------------------------------------------

ISSUE_MARKER_RE = re.compile(r"<!-- donner-fuzz:v2:([0-9a-f]{16}) -->")
ISSUE_URL_RE = re.compile(rf"https://github\.com/{re.escape(REPO)}/issues/\d+")
# Text that a fuzzer cannot have invented. It would come from the machine.
PRIVATE_INPUT_RE = re.compile(
    rb"PRIVATE KEY|github_pat_|gh[pousr]_[A-Za-z0-9]{20}|Authorization:|/(?:home|Users)/"
    rb"|(?:api[_-]?key|token|password)\s*[=:]", re.IGNORECASE)


def withheld_input_reason(data: bytes) -> Optional[str]:
    """Why an input must not be published, or None."""
    if len(data) > MAX_PUBLISHED_INPUT_BYTES:
        return f"the input has more than {MAX_PUBLISHED_INPUT_BYTES} bytes"
    local_names = (str(Path.home()), str(REPO_ROOT), socket.gethostname())
    if PRIVATE_INPUT_RE.search(data) or any(
            name and name.encode() in data for name in local_names):
        return "the input looks like it holds a credential or a local path"
    return None


def render_issue(crash: CrashInfo) -> tuple[str, str]:
    """Title and body of the issue. Raises ValueError for a crash that must not be published."""
    fault = fault_name(crash.signal)
    frames = published_frames(crash.stack_frames)
    if not crash.confirmed:
        raise ValueError("the crash is not confirmed")
    if not fault or not frames:
        raise ValueError("the report names no fault or no function")
    if not (re.fullmatch(r"//[\w./-]+:\w+", crash.fuzzer_label)
            and re.fullmatch(r"[0-9a-f]{40}", crash.commit)
            and re.fullmatch(r"[0-9a-f]{16}", crash.signature)
            and re.fullmatch(r"[0-9a-f]{64}", crash.binary_sha256)):
        raise ValueError("the source revision or the binary is not known")
    reason = withheld_input_reason(crash.input_bytes)
    if reason:
        raise ValueError(reason)

    title = f"Fuzzing crash: {crash.fuzzer_name} - {fault} in {frames[0]}"
    encoded = base64.b64encode(crash.input_bytes).decode("ascii")
    stack = "\n".join(frames)
    package, binary = crash.fuzzer_label[2:].split(":")
    body = f"""A fuzzer found an input that stops the program. Two replays gave the same result.

<!-- donner-fuzz:v2:{crash.signature} -->

- Fault: `{fault}`
- Fuzzer: `{crash.fuzzer_label}`
- Commit: `{crash.commit}`
- Input: {len(crash.input_bytes)} bytes, SHA-256 `{hashlib.sha256(crash.input_bytes).hexdigest()}`
- Fuzzer binary: SHA-256 `{crash.binary_sha256}`

### Stack

```text
{stack}
```

### Reproduce

At the commit above:

```sh
python3 -c 'import base64; open("repro.bin", "wb").write(base64.b64decode("{encoded}"))'
{" ".join(build_command(crash.configuration))} {crash.fuzzer_label}
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ./bazel-bin/{package}/{binary} -runs=1 repro.bin
```

Add the input to the fuzzer's corpus with the repair.
"""
    return (title if len(title) <= 120 else title[:117] + "..."), body


def _run_gh(arguments: list[str], stdin: str = "") -> str:
    """Output of one `gh api` call. Raises RuntimeError if there is no usable answer."""
    try:
        proc = subprocess.run(["gh", "api", *arguments], input=stdin, capture_output=True,
                              text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise RuntimeError(f"gh api: {type(e).__name__}") from e
    if proc.returncode != 0:
        raise RuntimeError(f"gh api: {proc.stderr.strip()[:200]}")
    return proc.stdout


def list_reported_crashes() -> dict[str, dict]:
    """Every crash that has an issue, open or closed, by signature.

    Lists the issues by label instead of searching them: GitHub's search index lags behind.
    """
    lines = _run_gh(["--method", "GET", "--paginate",
                     f"repos/{REPO}/issues?labels=crash&state=all&per_page=100",
                     "--jq", ".[] | {url: .html_url, state, body} | tojson"])
    reported: dict[str, dict] = {}
    for line in lines.splitlines():
        issue = json.loads(line)
        for signature in ISSUE_MARKER_RE.findall(issue["body"] or ""):
            if ISSUE_URL_RE.fullmatch(issue["url"]) and (
                    signature not in reported or issue["state"] == "open"):
                reported[signature] = {"url": issue["url"], "state": issue["state"]}
    return reported


def create_issue(title: str, body: str) -> str:
    """Create the issue and return its URL. Raises RuntimeError if that is not certain."""
    request = {"title": title, "body": body, "labels": ["crash"], "type": "Bug"}
    url = _run_gh(["--method", "POST", f"repos/{REPO}/issues", "--input", "-",
                   "--jq", ".html_url"], stdin=json.dumps(request)).strip()
    if not ISSUE_URL_RE.fullmatch(url):
        raise RuntimeError("gh api: the answer holds no issue")
    return url


def _submission_is_pending(entry: dict) -> bool:
    submitted = entry.get("pending")
    return bool(submitted) and (
        datetime.now(timezone.utc) - datetime.fromisoformat(submitted) < PENDING_TIMEOUT)


def file_crash(crash: CrashInfo, reported: dict[str, dict],
               batch: Optional[str] = None) -> tuple[bool, str]:
    """File one confirmed crash unless it has an issue. Returns (submitted, what happened)."""
    known = load_known_crashes()
    entry = known.get(crash.signature, {})
    issue = reported.get(crash.signature)
    if issue and issue["state"] == "closed":
        return False, (f"happens again at {crash.commit[:12]}, but its issue is closed: "
                       f"{issue['url']}")
    if issue or entry.get("issue_url"):
        return False, f"known: {issue['url'] if issue else entry['issue_url']}"
    if _submission_is_pending(entry):
        return False, "submitted before, without an answer from GitHub yet"
    if not crash.isolated:
        return False, "kept here: crashes are only filed with FUZZ_SANDBOX=1"
    try:
        title, body = render_issue(crash)
    except ValueError as e:
        return False, f"kept here: {e}"

    # Written before the request, so that an interrupted run does not file the crash twice.
    now = datetime.now(timezone.utc).isoformat()
    known[crash.signature] = {
        "fuzzer": crash.fuzzer_name,
        "crash_type": fault_name(crash.signal),
        "top_frame": function_name(crash.top_frame),
        "commit": crash.commit,
        "date": now,
        "crash_file": str(crash.crash_file),
        "pending": now,
        "batch": batch,
    }
    save_known_crashes(known)
    try:
        url = create_issue(title, body)
    except RuntimeError as e:
        return True, f"the issue may not exist, a later run checks: {e}"
    del known[crash.signature]["pending"]
    known[crash.signature]["issue_url"] = url
    save_known_crashes(known)
    return True, f"filed: {url}"


# ---------------------------------------------------------------------------
# Webhook notifications
# ---------------------------------------------------------------------------

def load_config() -> dict:
    """Load configuration from ~/.donner-fuzz/config.json."""
    if CONFIG_FILE.exists():
        with open(CONFIG_FILE) as f:
            return json.load(f)
    return {}


def send_webhook(crash: CrashInfo, webhook_url: str) -> None:
    """Send a crash notification to a webhook URL (Slack-compatible JSON)."""
    payload = {
        "text": (
            f"Fuzzing crash in `{crash.fuzzer_name}`: "
            f"{crash.crash_type} in `{crash.top_frame}` "
            f"(sig: `{crash.signature}`)"
        ),
        "blocks": [
            {
                "type": "section",
                "text": {
                    "type": "mrkdwn",
                    "text": (
                        f"*Fuzzing crash: {crash.fuzzer_name}*\n"
                        f"Type: `{crash.crash_type}` | Top frame: `{crash.top_frame}`\n"
                        f"Signature: `{crash.signature}` | Commit: `{crash.commit}`"
                    ),
                },
            },
        ],
    }
    data = json.dumps(payload).encode()
    req = urllib.request.Request(
        webhook_url,
        data=data,
        headers={"Content-Type": "application/json"},
    )
    try:
        urllib.request.urlopen(req, timeout=10)
    except Exception as e:
        print(f"    WARNING: webhook notification failed: {e}", file=sys.stderr)


# ---------------------------------------------------------------------------
# Process crashes from a run
# ---------------------------------------------------------------------------

def find_crashes_in_run(run_dir: Path) -> list[tuple[str, Path]]:
    """Find all crash artifacts in a run directory. A link could publish another file.

    Returns list of (fuzzer_name, crash_file_path) tuples.
    """
    crashes = []
    for fuzzer_dir in sorted(run_dir.iterdir()):
        crash_dir = fuzzer_dir / "crashes"
        if fuzzer_dir.is_symlink() or crash_dir.is_symlink() or not crash_dir.is_dir():
            continue
        for f in sorted(crash_dir.iterdir()):
            if f.is_file() and not f.is_symlink() and any(
                f.name.startswith(p) for p in ("crash-", "timeout-", "oom-", "leak-")
            ):
                crashes.append((fuzzer_dir.name, f))
    return crashes


def load_run_binaries(run_dir: Path, commit: str) -> dict[str, str]:
    """SHA-256 of each fuzzer of the run. Raises ValueError if it did not fuzz `commit`."""
    try:
        report = json.loads((run_dir / "run_report.json").read_text())
    except (OSError, ValueError) as e:
        raise ValueError("the run has no readable run_report.json") from e
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or report.get("commit") != commit:
        raise ValueError(f"the run fuzzed {report.get('commit')}, and the checkout is at {commit}")
    return {item["name"]: item.get("binary_sha256", "") for item in report.get("fuzzers", [])}


def confirm_crash(target: FuzzerTarget, crash_file: Path, commit: str,
                  recorded_sha256: str) -> CrashInfo:
    """Replay a crash twice. Raises ValueError with the reason if it is not confirmed."""
    crash = CrashInfo()
    crash.fuzzer_name = target.name
    crash.fuzzer_label = target.label
    crash.crash_file = crash_file
    crash.crash_type = classify_crash_type(crash_file.name)
    crash.commit = commit
    if crash.crash_type not in ("crash", "leak"):
        # These depend on how busy the machine is.
        raise ValueError(f"a {crash.crash_type} is not reported automatically")
    crash.binary_sha256 = file_sha256(target.binary_path)
    if crash.binary_sha256 != recorded_sha256:
        raise ValueError("the fuzzer was built again since the run")

    crash.input_bytes = crash_file.read_bytes()
    crash.isolated = sandbox_enabled()
    replays = []
    for _ in range(2):
        _, frames, signal = parse_stack_trace(reproduce_crash(target.binary_path, crash_file))
        if not frames or not fault_name(signal) or not published_frames(frames):
            hint = "" if symbolizer_path() else " (llvm-symbolizer is not found)"
            raise ValueError("the input does not crash the fuzzer again with a readable stack" + hint)
        replays.append((fault_name(signal), published_frames(frames)))
    if replays[0] != replays[1]:
        raise ValueError("the input crashes the fuzzer in two different ways")
    crash.stack_frames = frames
    crash.signal = signal
    crash.signature = crash_signature(target.label, *replays[0])
    crash.confirmed = True
    return crash


def confirm_crashes(run_dir: Path, targets: list[FuzzerTarget]) -> list[CrashInfo]:
    """The confirmed crashes of a run. Prints the reason for each of the others."""
    artifacts = find_crashes_in_run(run_dir)
    if not artifacts:
        print("No crash artifacts found.")
        return []
    commit = source_revision(REPO_ROOT)
    try:
        binaries = load_run_binaries(run_dir, commit)
    except ValueError as e:
        print(f"{len(artifacts)} crash artifact(s) kept here: {e}")
        return []

    target_map = {target.name: target for target in targets if target.binary_path}
    confirmed: dict[str, CrashInfo] = {}
    for fuzzer_name, crash_file in artifacts:
        name = f"{fuzzer_name}/{crash_file.name}"
        try:
            if fuzzer_name not in target_map:
                raise ValueError("there is no binary of this fuzzer")
            crash = confirm_crash(target_map[fuzzer_name], crash_file, commit,
                                  binaries.get(fuzzer_name, ""))
        except (OSError, ValueError) as e:
            print(f"  {name}: kept here: {e}")
            continue
        crash.configuration = run_configuration(run_dir)
        print(f"  {name}: {fault_name(crash.signal)} in {function_name(crash.top_frame)}, "
              f"signature {crash.signature}")
        confirmed.setdefault(crash.signature, crash)
    return list(confirmed.values())


def _preview_issues(crashes: list[CrashInfo]) -> None:
    """Print the issues that would be filed."""
    for crash in crashes:
        try:
            print("\n{}\n\n{}".format(*render_issue(crash)))
        except ValueError as e:
            print(f"  {crash.signature}: would be kept here: {e}")


def process_crashes(
    run_dir: Path,
    targets: list[FuzzerTarget],
    dry_run: bool = False,
    batch: Optional[str] = None,
) -> list[CrashInfo]:
    """Confirm the crashes of a run and file the new ones. Returns the confirmed crashes.

    Calls with the same `batch` share the limit of issues. Without one, the call has its own.
    """
    crashes = confirm_crashes(run_dir, targets)
    if dry_run:
        _preview_issues(crashes)
    if dry_run or not crashes:
        print(f"{len(crashes)} confirmed crash(es), nothing filed.")
        return crashes
    try:
        reported = list_reported_crashes()
    except (RuntimeError, ValueError) as e:
        print(f"Nothing filed, because the known issues cannot be read: {e}")
        return crashes

    submitted = sum(batch is not None and entry.get("batch") == batch
                    for entry in load_known_crashes().values())
    for crash in crashes:
        if submitted >= MAX_ISSUES_PER_RUN:
            print(f"  {crash.signature}: kept here: {MAX_ISSUES_PER_RUN} issues per run")
            continue
        was_submitted, message = file_crash(crash, reported, batch)
        submitted += was_submitted
        print(f"  {crash.signature}: {message}")
        webhook_url = load_config().get("webhook_url")
        if was_submitted and webhook_url:
            send_webhook(crash, webhook_url)
    return crashes


# ---------------------------------------------------------------------------
# CLI commands
# ---------------------------------------------------------------------------

def cmd_report(args: argparse.Namespace) -> None:
    """Process and report crashes from a fuzzing run."""
    if args.latest:
        run_dir = find_latest_run()
        if run_dir is None:
            print("ERROR: No runs found.", file=sys.stderr)
            sys.exit(1)
    elif args.run_dir:
        run_dir = Path(args.run_dir).expanduser()
    else:
        print("ERROR: Specify --run-dir or --latest", file=sys.stderr)
        sys.exit(1)

    if not run_dir.is_dir():
        print(f"ERROR: Run directory not found: {run_dir}", file=sys.stderr)
        sys.exit(1)

    print(f"Processing crashes from: {run_dir}")

    configuration = run_configuration(run_dir)
    targets = discover_targets(REPO_ROOT, configuration=configuration)
    if not targets:
        print("ERROR: No fuzzer targets found.", file=sys.stderr)
        sys.exit(1)

    if not build_targets(REPO_ROOT, targets, configuration):
        sys.exit(1)

    process_crashes(run_dir, targets, dry_run=args.dry_run, batch=args.batch)


def cmd_list(args: argparse.Namespace) -> None:
    """List known crashes."""
    known = load_known_crashes()
    if not known:
        print("No known crashes.")
        return

    print(f"{'Signature':<18} {'Fuzzer':<35} {'Type':<10} {'Top Frame':<40} {'Issue'}")
    print("-" * 120)
    for sig, info in sorted(known.items(), key=lambda x: x[1].get("date", "")):
        print(
            f"{sig:<18} {info.get('fuzzer', '?'):<35} {info.get('crash_type', '?'):<10} "
            f"{info.get('top_frame', '?'):<40} {info.get('issue_url', 'N/A')}"
        )


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> None:
    parser = argparse.ArgumentParser(
        description="Crash reporting for Donner continuous fuzzing",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    p_report = subparsers.add_parser("report", help="Process and report crashes")
    p_report.add_argument("--run-dir", type=str, help="Path to a specific run directory")
    p_report.add_argument("--latest", action="store_true", help="Use the most recent run")
    p_report.add_argument("--batch",
                          help=f"Any name. All reports with the same one file at most "
                               f"{MAX_ISSUES_PER_RUN} issues together")
    p_report.add_argument("--dry-run", action="store_true",
                          help="Confirm crashes and print the issues without contacting GitHub")

    subparsers.add_parser("list", help="List known crashes")

    args = parser.parse_args()
    if args.command == "report":
        cmd_report(args)
    elif args.command == "list":
        cmd_list(args)


if __name__ == "__main__":
    main()
