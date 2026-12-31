#!/usr/bin/env python3
"""Audit static stack-frame sizes from compiler -fstack-usage (.su) files.

Scans one or more `.su` files or directories for functions exceeding `--max-bytes`,
skipping entries explicitly listed in an optional `--allowlist` file (one
`path:symbol` or `symbol` entry per line). Exits non-zero if any non-allowlisted
function exceeds the limit.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path


def load_allowlist(path: Path | None) -> set[str]:
  if path is None:
    return set()
  entries: set[str] = set()
  for raw in path.read_text(encoding="utf-8").splitlines():
    line = raw.strip()
    if line and not line.startswith("#"):
      entries.add(line)
  return entries


def iter_su_files(inputs: list[Path]) -> list[Path]:
  files: list[Path] = []
  for item in inputs:
    if item.is_dir():
      files.extend(sorted(item.rglob("*.su")))
    elif item.is_file():
      files.append(item)
  return files


def parse_su_line(line: str) -> tuple[str, int, str] | None:
  parts = line.rstrip("\n").split("\t")
  if len(parts) < 3:
    return None
  location = parts[0]
  try:
    frame_bytes = int(parts[1])
  except ValueError:
    return None
  qualifier = parts[2]
  return location, frame_bytes, qualifier


def collect_records(inputs: list[Path]) -> list[tuple[int, str, str]]:
  records: list[tuple[int, str, str]] = []
  for su_file in iter_su_files(inputs):
    for line in su_file.read_text(encoding="utf-8", errors="replace").splitlines():
      parsed = parse_su_line(line)
      if parsed is not None:
        location, frame_bytes, qualifier = parsed
        records.append((frame_bytes, location, qualifier))
  records.sort(key=lambda item: item[0], reverse=True)
  return records


def find_violations(
    records: list[tuple[int, str, str]],
    max_bytes: int,
    allowlist: set[str],
) -> list[tuple[int, str, str]]:
  violations: list[tuple[int, str, str]] = []
  for frame_bytes, location, qualifier in records:
    if frame_bytes <= max_bytes:
      break
    symbol = location.split(":")[-1]
    if location not in allowlist and symbol not in allowlist:
      violations.append((frame_bytes, location, qualifier))
  return violations


def main(argv: list[str]) -> int:
  parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
  parser.add_argument("inputs", nargs="+", type=Path, help=".su files or directories")
  parser.add_argument("--max-bytes", type=int, default=16384, help="Frame-size ceiling in bytes")
  parser.add_argument("--allowlist", type=Path, default=None, help="Optional allowlist file")
  parser.add_argument("--top", type=int, default=20, help="Print the top N largest frames")
  args = parser.parse_args(argv[1:])

  records = collect_records(args.inputs)
  print(f"Scanned {len(records)} stack-usage entries (limit={args.max_bytes} bytes).")
  for frame_bytes, location, qualifier in records[: args.top]:
    print(f"  {frame_bytes:8d}  {qualifier:16s}  {location}")

  violations = find_violations(records, args.max_bytes, load_allowlist(args.allowlist))
  if violations:
    print(
        f"\n{len(violations)} function(s) exceed {args.max_bytes} bytes:",
        file=sys.stderr,
    )
    for frame_bytes, location, qualifier in violations:
      print(f"  {frame_bytes:8d}  {qualifier:16s}  {location}", file=sys.stderr)
    return 1
  return 0


if __name__ == "__main__":
  raise SystemExit(main(sys.argv))
