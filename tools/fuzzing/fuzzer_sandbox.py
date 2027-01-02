"""Starts fuzzer binaries without credentials, and on request in a sandbox.

A fuzzer runs mutated input through code that may be broken, so the process gets a small, fixed
environment. With FUZZ_SANDBOX=1 it also runs under bubblewrap: no network, no home directory, no
view of other processes, and read-only access to the build output that it needs.
"""

import glob
import os
import shutil
from pathlib import Path
from typing import Iterable

SYSTEM_PATHS = ("/usr", "/lib", "/lib64", "/etc/ld.so.cache", "/etc/fonts")


def sandbox_enabled() -> bool:
    return os.environ.get("FUZZ_SANDBOX") == "1"


def symbolizer_path() -> str | None:
    """llvm-symbolizer, without which a stack has no function names."""
    found = os.environ.get("ASAN_SYMBOLIZER_PATH") or shutil.which("llvm-symbolizer")
    # Debian and Ubuntu install it with clang, but not on PATH.
    found = found or max(glob.glob("/usr/lib/llvm-*/bin/llvm-symbolizer"), default=None)
    return str(Path(found).resolve()) if found else None


def fuzzer_environment(binary: Path) -> dict[str, str]:
    """The whole environment of a fuzzer process. Nothing else is passed on."""
    environment = {
        "PATH": "/usr/bin:/bin",
        "HOME": "/nonexistent",
        "LANG": "C.UTF-8",
        "TMPDIR": "/tmp" if sandbox_enabled() else os.environ.get("TMPDIR", "/tmp"),
        # Without halt_on_error, a fuzzer prints undefined behavior and goes on.
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1",
    }
    symbolizer = symbolizer_path()
    if symbolizer:
        environment["ASAN_SYMBOLIZER_PATH"] = symbolizer
    resolved = Path(binary).resolve()
    runfiles = Path(f"{resolved}.runfiles")
    if runfiles.is_dir():
        environment["RUNFILES_DIR"] = str(runfiles)
        environment["TEST_SRCDIR"] = str(runfiles)
    else:
        manifest = Path(f"{resolved}.runfiles_manifest")
        if manifest.is_file():
            environment["RUNFILES_MANIFEST_FILE"] = str(manifest)
    return environment


def _build_output_paths(binary: Path) -> list[Path]:
    """The outputs and external sources of the build that made `binary`.

    The links in a runfiles tree point to both. Other output bases stay hidden.
    """
    for parent in binary.parents:
        if parent.name == "execroot":
            workspace = parent / binary.relative_to(parent).parts[0]
            return [path for path in (workspace / "bazel-out", parent.parent / "external")
                    if path.is_dir()]
    return []


def _hide_git_data(repo: Path) -> list[str]:
    git = repo / ".git"
    if git.is_dir():
        return ["--tmpfs", str(git)]
    if git.exists():
        return ["--ro-bind", "/dev/null", str(git)]
    return []


def fuzzer_command(binary: Path, arguments: Iterable, *, repo: Path,
                   read_only: Iterable[Path] = (), writable: Iterable[Path] = ()) -> list[str]:
    """The command that runs `binary`. Raises if a sandbox is asked for and there is none."""
    binary = Path(binary).resolve(strict=True)
    program = [str(binary), *map(str, arguments)]
    if not sandbox_enabled():
        return program
    bubblewrap = shutil.which("bwrap")
    if not bubblewrap:
        raise RuntimeError("FUZZ_SANDBOX=1 needs bubblewrap (bwrap)")

    command = [bubblewrap, "--unshare-all", "--die-with-parent", "--new-session", "--clearenv"]
    for name, value in fuzzer_environment(binary).items():
        command += ["--setenv", name, value]
    for path in SYSTEM_PATHS:
        if Path(path).exists():
            command += ["--ro-bind", path, path]
    command += ["--symlink", "usr/bin", "/bin", "--proc", "/proc", "--dev", "/dev",
                "--tmpfs", "/tmp"]

    repo = Path(repo).resolve(strict=True)
    visible = [repo, *_build_output_paths(binary), binary]
    symbolizer = symbolizer_path()
    if symbolizer and Path(symbolizer).exists():
        visible.append(Path(symbolizer))
    visible += [Path(path).resolve(strict=True) for path in read_only]
    for path in visible:
        command += ["--ro-bind", str(path), str(path)]
    command += _hide_git_data(repo)
    for path in writable:
        path = Path(path).resolve(strict=True)
        command += ["--bind", str(path), str(path)]
    return command + ["--chdir", str(repo), "--", *program]
