"""Report nightly sanitizer test wall times against Bazel test timeouts from BEP JSON."""

import argparse
from dataclasses import dataclass, field
import json
from pathlib import Path
import re
import sys


TEST_SIZE_TIMEOUT_SECONDS = {
    "SMALL": 60,
    "MEDIUM": 300,
    "LARGE": 900,
    "ENORMOUS": 3600,
}

TEST_TIMEOUT_SECONDS = {
    "SHORT": 60,
    "MODERATE": 300,
    "LONG": 900,
    "ETERNAL": 3600,
}

_DURATION_SECONDS_RE = re.compile(r"^([0-9]+(?:\.[0-9]+)?)s$")


@dataclass(frozen=True)
class TestTiming:
    """One testResult timing record extracted from a Bazel BEP stream."""

    phase: str
    label: str
    shard: int
    attempt: int
    status: str
    cached: bool
    duration_ms: int
    test_size: str
    timeout_s: int | float | None

    @property
    def fraction(self):
        """Fraction of the target timeout consumed, or None when timeout is unknown."""
        if self.timeout_s is None or self.timeout_s <= 0:
            return None
        return self.duration_ms / (self.timeout_s * 1000.0)


@dataclass
class PhaseTiming:
    """Aggregated timing statistics for one sanitizer phase BEP file."""

    phase: str
    has_bep: bool = False
    malformed_lines: int = 0
    timings: list[TestTiming] = field(default_factory=list)
    cached_without_timing: int = 0
    uncached_without_timing: int = 0
    unknown_timeout_count: int = 0


def _parse_millis(raw):
    if isinstance(raw, bool) or raw is None:
        return None
    if isinstance(raw, int):
        return raw if raw >= 0 else None
    if isinstance(raw, str) and raw.isdigit():
        return int(raw)
    return None


def _parse_proto_duration_ms(raw):
    if not isinstance(raw, str):
        return None
    match = _DURATION_SECONDS_RE.match(raw.strip())
    if not match:
        return None
    return round(float(match.group(1)) * 1000.0)


def parse_duration_ms(body):
    """Return test attempt duration in milliseconds from a BEP testResult dict, or None."""
    millis = _parse_millis(body.get("testAttemptDurationMillis"))
    if millis is not None and millis > 0:
        return millis
    proto_ms = _parse_proto_duration_ms(body.get("testAttemptDuration"))
    if proto_ms is not None:
        return proto_ms
    return millis


def _parse_timeout_text(text):
    named = TEST_TIMEOUT_SECONDS.get(text.upper())
    if named is not None:
        return named
    if text.isdigit():
        value = int(text)
        return value if value > 0 else None
    duration_ms = _parse_proto_duration_ms(text)
    if duration_ms is None or duration_ms <= 0:
        return None
    if duration_ms % 1000 == 0:
        return duration_ms // 1000
    return duration_ms / 1000.0


def _parse_timeout_seconds_value(raw):
    if isinstance(raw, bool) or raw is None:
        return None
    if isinstance(raw, int):
        return raw if raw > 0 else None
    if isinstance(raw, str):
        return _parse_timeout_text(raw.strip())
    return None


def parse_timeout_seconds(completed):
    """Return effective test timeout in seconds from a BEP TargetComplete dict, or None."""
    for key in ("testTimeout", "testTimeoutSeconds"):
        timeout_s = _parse_timeout_seconds_value(completed.get(key))
        if timeout_s is not None:
            return timeout_s
    return None


def _is_cached(body):
    execution = body.get("executionInfo", {})
    return bool(body.get("cachedLocally") or execution.get("cachedRemotely"))


def _read_bep_events(bep_path, phase_timing):
    events = []
    with bep_path.open("r", encoding="utf-8", errors="replace") as stream:
        for raw_line in stream:
            line = raw_line.strip()
            if not line:
                continue
            try:
                events.append(json.loads(line))
            except json.JSONDecodeError:
                phase_timing.malformed_lines += 1
    return events


def _collect_test_sizes(events):
    sizes = {}
    for event in events:
        event_id = event.get("id", {})
        target = event_id.get("targetConfigured")
        if not target:
            continue
        size = event.get("configured", {}).get("testSize", "")
        label = target.get("label", "")
        if label and size in TEST_SIZE_TIMEOUT_SECONDS:
            sizes[label] = size
    return sizes


def _collect_test_timeouts(events):
    timeouts = {}
    for event in events:
        target = event.get("id", {}).get("targetCompleted")
        completed = event.get("completed")
        if not target or not isinstance(completed, dict):
            continue
        label = target.get("label", "")
        timeout_s = parse_timeout_seconds(completed)
        if label and timeout_s is not None:
            timeouts[label] = timeout_s
    return timeouts


def _record_test_result(event, phase_timing, test_sizes, test_timeouts):
    result_id = event.get("id", {}).get("testResult")
    body = event.get("testResult")
    if not result_id or not isinstance(body, dict):
        return
    cached = _is_cached(body)
    duration_ms = parse_duration_ms(body)
    if duration_ms is None:
        if cached:
            phase_timing.cached_without_timing += 1
        else:
            phase_timing.uncached_without_timing += 1
        return
    label = result_id.get("label", "<unknown>")
    test_size = test_sizes.get(label, "")
    timeout_s = test_timeouts.get(label)
    if timeout_s is None:
        timeout_s = TEST_SIZE_TIMEOUT_SECONDS.get(test_size)
    if timeout_s is None:
        phase_timing.unknown_timeout_count += 1
    phase_timing.timings.append(
        TestTiming(
            phase=phase_timing.phase,
            label=label,
            shard=int(result_id.get("shard", 1)),
            attempt=int(result_id.get("attempt", 1)),
            status=body.get("status", "UNKNOWN"),
            cached=cached,
            duration_ms=duration_ms,
            test_size=test_size or "UNKNOWN",
            timeout_s=timeout_s,
        )
    )


def parse_phase_timings(phase, phase_dir):
    """Parse one phase directory's bep.json into a PhaseTiming record."""
    result = PhaseTiming(phase=phase)
    bep_path = phase_dir / "bep.json"
    if not bep_path.is_file():
        return result
    result.has_bep = True
    events = _read_bep_events(bep_path, result)
    test_sizes = _collect_test_sizes(events)
    test_timeouts = _collect_test_timeouts(events)
    for event in events:
        _record_test_result(event, result, test_sizes, test_timeouts)
    return result


def collect_timings(diagnostics_dir):
    """Parse every phase subdirectory under diagnostics_dir."""
    if not diagnostics_dir.is_dir():
        return []
    phase_dirs = sorted(path for path in diagnostics_dir.iterdir() if path.is_dir())
    return [parse_phase_timings(path.name, path) for path in phase_dirs]


def find_flagged(phases, threshold):
    """Return timings whose fraction of timeout meets or exceeds threshold."""
    flagged = [
        item
        for phase in phases
        for item in phase.timings
        if item.fraction is not None and item.fraction >= threshold
    ]
    return sorted(flagged, key=lambda item: (-(item.fraction or 0.0), -item.duration_ms))


def _format_timing_row(item):
    timeout_text = f"{item.timeout_s}s" if item.timeout_s is not None else "unknown"
    pct_text = f"{item.fraction * 100.0:.1f}%" if item.fraction is not None else "n/a"
    cached_text = "yes" if item.cached else "no"
    return (
        f"| {item.phase} | {item.label} | {item.shard} | {item.attempt} | "
        f"{item.test_size} | {item.duration_ms / 1000.0:.1f}s | {timeout_text} | "
        f"{pct_text} | {item.status} | {cached_text} |"
    )


def _timing_table(items):
    header = [
        "| phase | target | shard | attempt | size | duration | timeout | pct | status | cached |",
        "| --- | --- | ---: | ---: | --- | ---: | ---: | ---: | --- | --- |",
    ]
    return header + [_format_timing_row(item) for item in items]


def _phase_summary_table(phases, flagged_counts):
    lines = [
        "| phase | bep | timed | cached (no timing) | uncached (no timing) | "
        "unknown timeout | flagged | malformed lines |",
        "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for phase in phases:
        bep_text = "yes" if phase.has_bep else "missing"
        lines.append(
            f"| {phase.phase} | {bep_text} | {len(phase.timings)} | "
            f"{phase.cached_without_timing} | {phase.uncached_without_timing} | "
            f"{phase.unknown_timeout_count} | {flagged_counts.get(phase.phase, 0)} | "
            f"{phase.malformed_lines} |"
        )
    return lines


def _flagged_counts(flagged):
    counts = {}
    for item in flagged:
        counts[item.phase] = counts.get(item.phase, 0) + 1
    return counts


def render_report(phases, threshold, top_n):
    """Render a markdown timing report and return (markdown, flagged_timings)."""
    pct = threshold * 100.0
    flagged = find_flagged(phases, threshold)
    lines = [
        "## Sanitizer Test Timing Report",
        "",
        f"Threshold: {pct:.0f}% of effective Bazel test timeout "
        "(fallback: SMALL=60s, MEDIUM=300s, LARGE=900s, ENORMOUS=3600s).",
        "",
    ]
    if not phases:
        lines.append("No sanitizer phase directories found.")
        return "\n".join(lines) + "\n", flagged

    lines.append(f"### Flagged ({len(flagged)})")
    lines.append("")
    if flagged:
        lines.extend(_timing_table(flagged))
    else:
        lines.append(f"No recorded sanitizer test reached {pct:.0f}% of its timeout.")
    lines.append("")

    lines.append("### Phase Summary")
    lines.append("")
    lines.extend(_phase_summary_table(phases, _flagged_counts(flagged)))
    lines.append("")

    all_timings = sorted(
        (item for phase in phases for item in phase.timings),
        key=lambda item: (-item.duration_ms, item.phase, item.label, item.shard),
    )
    if top_n > 0 and all_timings:
        lines.append(f"### Slowest Recorded Tests (top {min(top_n, len(all_timings))})")
        lines.append("")
        lines.extend(_timing_table(all_timings[:top_n]))
        lines.append("")
    return "\n".join(lines), flagged


def _append_step_summary(summary_path, report):
    if not summary_path:
        return
    path = Path(summary_path)
    prefix = "\n" if path.is_file() and path.stat().st_size > 0 else ""
    with path.open("a", encoding="utf-8") as stream:
        stream.write(prefix + report)


def _parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--diagnostics-dir", required=True, type=Path)
    parser.add_argument("--output", type=Path, default=None)
    parser.add_argument("--step-summary", default="")
    parser.add_argument("--threshold", type=float, default=0.5)
    parser.add_argument("--top", type=int, default=15)
    parser.add_argument("--fail-on-warning", action="store_true")
    args = parser.parse_args(argv)
    if not (0.0 < args.threshold <= 1.0):
        parser.error("--threshold must be in (0.0, 1.0]")
    if args.top < 0:
        parser.error("--top must be non-negative")
    return args


def main(argv=None):
    args = _parse_args(argv)
    phases = collect_timings(args.diagnostics_dir)
    report, flagged = render_report(phases, args.threshold, args.top)
    if args.output is not None:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(report, encoding="utf-8")
    _append_step_summary(args.step_summary, report)
    sys.stdout.write(report)
    if args.fail_on_warning and flagged:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
