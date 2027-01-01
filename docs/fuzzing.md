# Fuzzing {#Fuzzing}

The parsers and subparsers in Donner SVG have fuzzers that harden the implementation and surface
new edge cases. Fuzzing uses [libFuzzer](https://llvm.org/docs/LibFuzzer.html).

Keep fuzzer invariants active in optimized builds with `UTILS_RELEASE_ASSERT`; debug-only assertions
disappear under `NDEBUG`. macOS fuzzers link the pinned LLVM libFuzzer archive against the platform
C++ runtime, preserving the configured deployment target.

## Running a Fuzzer

To run a fuzzer, first build it with `--config=asan-fuzzer`:

```sh
bazel build --config=asan-fuzzer //donner/css/parser:declaration_list_parser_fuzzer
```

Then run it, passing a directory to hold the corpus. It runs until it hits a crash or is stopped
with Ctrl-C.

```sh
mkdir ~/declcorpus
bazel-bin/donner/css/parser/declaration_list_parser_fuzzer ~/declcorpus/
```

To raise throughput, run several jobs at once:

```sh
bazel-bin/donner/css/parser/declaration_list_parser_fuzzer ~/declcorpus/ -jobs=8
```

When a failure occurs, libFuzzer writes a repro file. Copy it into the in-tree corpus directory to
guard against regressions; corpus files are checked during normal `bazel test //...` runs.

```sh
mv ./crash-0f6f12d023e0ad5ed83b29763cd67315e0ee0c6b donner/css/parser/tests/declaration_list_parser_corpus/
```

# To run all fuzz tests

```sh
bazel test --config=asan-fuzzer --test_tag_filters=fuzz_target //...
```

# Continuous Fuzzing {#ContinuousFuzzing}

Donner includes a continuous fuzzing harness that runs all fuzzer targets for extended periods,
stops when coverage plateaus, manages the corpus across runs, and reports crashes.

See the [design doc](design_docs/0012-continuous_fuzzing.md) for the architecture.

## Quick Start

```sh
# Run all fuzzers (5 min each, 4 workers):
python3 tools/fuzzing/run_continuous_fuzz.py

# Longer run with 8 workers, 15 min per fuzzer, 1 hour total cap:
python3 tools/fuzzing/run_continuous_fuzz.py --workers=8 --fuzzer-time=900 --max-total-time=3600

# Filter to specific fuzzers:
python3 tools/fuzzing/run_continuous_fuzz.py --filter=svg_parser

# Fuzz another build configuration (text-full or geode), with the fuzzers that are tagged for it:
python3 tools/fuzzing/run_continuous_fuzz.py --configuration=text-full

# Run + auto-minimize corpus afterward:
python3 tools/fuzzing/run_continuous_fuzz.py --minimize
```

## Fuzzer Order

`--max-total-time` can end a run before every fuzzer had a turn. The fuzzers that waited longest go
first in the next run, and new ones before all others. A fuzzer that the limit cut short counts as
run. To start again in the order of the names, delete `~/.donner-fuzz/last_turns/`.

## Plateau Detection

Fuzzers stop automatically when edge coverage stops growing. The `--plateau-timeout` flag
(default: 10 minutes) sets how long to wait after the last new coverage before terminating,
so a saturated fuzzer does not keep consuming compute.

## Corpus Management

```sh
# Minimize the latest run into persistent corpus:
python3 tools/fuzzing/manage_corpus.py minimize --latest

# Copy persistent corpus into in-tree directories (for committing):
python3 tools/fuzzing/manage_corpus.py update-intree

# Show corpus sizes:
python3 tools/fuzzing/manage_corpus.py stats
```

## Crash Reporting

```sh
# Confirm the crashes of the latest run and print the issues, without contacting GitHub:
python3 tools/fuzzing/crash_reporter.py report --latest --dry-run

# Confirm them and file GitHub issues for the new ones. Needs bubblewrap (Linux) and `gh`.
# Both commands need llvm-symbolizer. Set ASAN_SYMBOLIZER_PATH if it is not found:
FUZZ_SANDBOX=1 python3 tools/fuzzing/crash_reporter.py report --latest

# List known crashes:
python3 tools/fuzzing/crash_reporter.py list
```

A crash is filed when its input stops the same fuzzer binary, built from the checked out commit,
twice in the same way. Timeouts and out-of-memory reports are not filed. The issue has the input,
so that anybody can reproduce the crash. An input over 24 KB, or one that looks like it holds a
credential or a local path, is kept on the machine, and so are all crashes after the fifth of a
run. The tool prints the reason for each crash that it does not file.

## Dashboard

```sh
python3 tools/fuzzing/dashboard.py           # Summary of recent runs
python3 tools/fuzzing/dashboard.py --json    # Machine-readable output
```

## Automated Runs (Docker)

The harness runs in a Docker container with docker compose:

```sh
cd tools/fuzzing
docker compose up -d          # Start continuous fuzzing
docker compose logs -f fuzz   # Watch output
docker compose exec fuzz python3 tools/fuzzing/dashboard.py  # Dashboard
docker compose down           # Stop
```

See `tools/fuzzing/docker-compose.yml` for configuration.
