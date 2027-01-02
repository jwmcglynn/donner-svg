"""What the fuzzing tools publish, change and keep, seen from outside.

Each test runs the real command line tools on a small Git repository. `bazel`, `gh` and the fuzzer
are fakes on PATH, so nothing is built and nothing reaches GitHub.
"""

import base64
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = Path(__file__).parent.parent
sys.path.insert(0, str(TOOLS))

from manage_corpus import minimize_target
from run_continuous_fuzz import FuzzerTarget
from tests.tool_test_case import FAKE_FUZZER_START, HOST_PATH

LABEL = "//donner/test:parser_fuzzer_bin"
TOKEN = "token-of-the-reporter"

# Knows the fuzzers of a file, and for each "built", "broken" or "incompatible". Like Bazel, it refuses
# an incompatible target that is named, unless it may skip it, and stops at the first broken one,
# unless it may go on. "geode" needs --config=geode, and a query for the tag fuzz_geode finds it.
FAKE_BAZEL = """
import json, os, sys
log = os.environ["TEST_LOG"]
with open(os.path.join(log, "tokens"), "a") as tokens:
    print("bazel", os.environ.get("GH_TOKEN", "none"), file=tokens)
fuzzers = json.load(open(os.path.join(log, "fuzzers.json")))
if sys.argv[1] == "query":
    if '"fuzz_geode"' in sys.argv[2]:
        fuzzers = [label for label in fuzzers if fuzzers[label] == "geode"]
    print("\\n".join(fuzzers))
    sys.exit(0)
geode = "built" if "--config=geode" in sys.argv else "incompatible"
fuzzers = {label: geode if state == "geode" else state
           for label, state in fuzzers.items() if label in sys.argv}
states = [fuzzers[argument] for argument in sys.argv if argument in fuzzers]
if "incompatible" in states and "--skip_incompatible_explicit_targets" not in sys.argv:
    sys.exit("ERROR: target is incompatible and cannot be built, but was explicitly requested")
events = [a.split("=", 1)[1] for a in sys.argv if a.startswith("--build_event_json_file=")]
with open(events[0] if events else os.devnull, "w") as file:
    print(json.dumps({"id": {"started": {}}, "started": {}}), file=file)
    for label, state in fuzzers.items():
        outcome = {"built": {"completed": {"success": True}}, "broken": {"completed": {}},
                   "incompatible": {"aborted": {"reason": "SKIPPED"}}}[state]
        if state == "built" and "broken" in states and "--keep_going" not in sys.argv:
            outcome = {"aborted": {"reason": "INCOMPLETE"}}
        print(json.dumps({"id": {"targetCompleted": {"label": label}}, **outcome}), file=file)
sys.exit("ERROR: Build did NOT complete successfully" if "broken" in states else 0)
"""

# Keeps the issues in a file. Knows the call of `gh issue create` and the two calls of `gh api`.
# "answer" says how it answers a new issue: "url", "error" and "nothing" (both without an issue), or
# "lost" (the issue exists, but the answer does not arrive).
FAKE_GH = """
import json, os, sys
store = os.path.join(os.environ["TEST_LOG"], "github.json")
github = json.load(open(store))
arguments = sys.argv[1:]
def value(name):
    return arguments[arguments.index(name) + 1]
if github["offline"]:
    sys.exit("error connecting to api.github.com")
if arguments[0] == "api" and "GET" in arguments:
    for issue in github["issues"]:
        if "crash" in issue["labels"]:
            print(json.dumps({key: issue[key] for key in ("url", "state", "body")}))
    sys.exit(0)
if arguments[0] == "api":
    request = json.load(sys.stdin)
else:
    request = {"title": value("--title"), "body": value("--body"), "type": None,
               "labels": value("--label").split(",")}
number = github["next_number"]
github["next_number"] += 1
github["requests"].append(request)
url = f"https://github.com/jwmcglynn/donner-svg/issues/{number}"
if github["answer"] in ("url", "lost"):
    github["issues"].append({**request, "url": url, "state": "open"})
json.dump(github, open(store, "w"))
if github["answer"] in ("error", "lost"):
    sys.exit("HTTP 502")
if github["answer"] == "url":
    print(url)
"""

# Runs the program behind "--" with the environment of --setenv only.
FAKE_BWRAP = FAKE_FUZZER_START + """
environment=()
while [ "$1" != -- ]; do
    [ "$1" = --setenv ] && environment+=("$2=$3")
    shift
done
shift
exec env -i "${environment[@]}" "$@"
"""

# Crashes when the input says so: each line of the input is a line of its report.
# With an artifact prefix it is a fuzzing run, which leaves what the seed file tells it.
FAKE_FUZZER = FAKE_FUZZER_START + """
echo "fuzzer ${GH_TOKEN:-none}" >> "${0%/*}/tokens"
for argument in "$@"; do
    case "$argument" in
        -merge=1) merge=1 ;;
        -artifact_prefix=*) artifacts="${argument#-artifact_prefix=}" ;;
        -*) ;;
        *) [ -n "$merge" ] && { cp "${0%/*}/found" "$argument/seed"; exit 0; }
           input="$argument" ;;
    esac
done
if [ -n "$artifacts" ]; then
    input="${0%/*}/found"
    cp "$input" "${artifacts}crash-found"
fi
cat "$input" >&2
grep -q "ERROR:\\|runtime error:" "$input" || exit 0
exit 77
"""


OVERFLOW = "AddressSanitizer: heap-buffer-overflow on address 0x12"


def crash_report(*functions: str, error: str = OVERFLOW) -> str:
    """The text that a fuzzer prints for a crash in `functions`, the innermost first."""
    lines = [f"==12==ERROR: {error}"]
    for index, function in enumerate([*functions, "LLVMFuzzerTestOneInput",
                                      "fuzzer::Fuzzer::RunOne(unsigned char const*)"]):
        lines.append(f"    #{index} 0x55{index} in {function} /build/donner/file.cc:1:2")
    return "\n".join([*lines, "SUMMARY: " + error.split(":")[0], ""])


class FuzzingToolsTest(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(directory.cleanup)
        cls.shared = Path(directory.name)
        repo = cls.shared / "repo"
        repo.mkdir()
        (repo / ".gitignore").write_text("bazel-*\n")
        for arguments in (["init", "-q", "-b", "main", "--template="], ["add", "."],
                          ["commit", "-q", "-m", "Fixture"]):
            cls.git_in(repo, *arguments)

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.home = self.root / "home"
        self.state = self.home / ".donner-fuzz"
        self.repo = self.root / "repo"
        self.bin = self.root / "bin"
        self.log = self.root / "log"
        for path in (self.state, self.bin, self.log):
            path.mkdir(parents=True)
        shutil.copytree(self.shared / "repo", self.repo)

        self.fuzzer = self.repo / "bazel-bin" / "donner" / "test" / "parser_fuzzer_bin"
        self.fuzzer.parent.mkdir(parents=True)
        self.script(self.fuzzer, FAKE_FUZZER)
        self.python_script(self.bin / "bazel", FAKE_BAZEL)
        self.set_fuzzers(parser_fuzzer="built")
        self.python_script(self.bin / "gh", FAKE_GH)
        self.script(self.bin / "bwrap", FAKE_BWRAP)
        self.script(self.bin / "python3", f'#!/bin/sh\nexec "{sys.executable}" "$@"\n')
        self.set_github()

    # Helpers -----------------------------------------------------------------------------------

    def script(self, path: Path, text: str) -> None:
        path.write_text(text)
        path.chmod(0o755)

    def python_script(self, path: Path, text: str) -> None:
        # The path of the interpreter can be too long for a "#!" line. -I and -S make the start faster.
        code = path.with_suffix(".py")
        code.write_text(text)
        self.script(path, f'#!/bin/sh\nexec "{sys.executable}" -I -S "{code}" "$@"\n')

    @staticmethod
    def git_in(repo: Path, *arguments: str) -> str:
        return subprocess.run(
            ["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
             "-C", str(repo), *arguments],
            check=True, capture_output=True, text=True).stdout.strip()

    def git(self, *arguments: str) -> str:
        return self.git_in(self.repo, *arguments)

    def commit(self) -> None:
        self.git("commit", "-q", "--allow-empty", "-m", "Fixture")

    def set_fuzzers(self, **states: str) -> None:
        """The fuzzers of the repository. Each has a binary, which can be left from an old build."""
        self.log.joinpath("fuzzers.json").write_text(json.dumps(
            {f"//donner/test:{name}_bin": state for name, state in states.items()}))
        for name in states:
            self.script(self.fuzzer.with_name(f"{name}_bin"), FAKE_FUZZER)

    def set_github(self, **changes) -> None:
        path = self.log / "github.json"
        github = json.loads(path.read_text()) if path.exists() else {
            "issues": [], "requests": [], "next_number": 1, "offline": False, "answer": "url"}
        path.write_text(json.dumps({**github, **changes}))

    def github(self) -> dict:
        return json.loads((self.log / "github.json").read_text())

    def add_run(self, *inputs: str | bytes, name: str = "parser_fuzzer",
                configuration: str = "default") -> Path:
        """A finished run of the current commit and one fuzzer that found `inputs`."""
        number = len(list((self.state / "runs").glob("*")))
        run = self.state / "runs" / f"20260101-00000{number}"
        crashes = run / name / "crashes"
        crashes.mkdir(parents=True)
        binary = self.fuzzer.with_name(name.removesuffix(".geode") + "_bin")
        for index, data in enumerate(inputs):
            (crashes / f"crash-{index}").write_bytes(
                data.encode() if isinstance(data, str) else data)
        (run / "run_report.json").write_text(json.dumps({
            "commit": self.git("rev-parse", "HEAD"),
            "configuration": configuration,
            "fuzzers": [{
                "name": name,
                "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
            }],
        }))
        return run

    def environment(self, **changes: str) -> dict[str, str]:
        return {"PATH": f"{self.bin}:{HOST_PATH}", "HOME": str(self.home),
                "TEST_LOG": str(self.log), "GH_TOKEN": TOKEN,
                "PYTHONPYCACHEPREFIX": str(self.shared / "pycache"),
                "FUZZ_SANDBOX": "1", "FUZZ_STATE_DIR": str(self.state),
                "FUZZ_REPO_DIR": str(self.repo), "FUZZ_QUIET_MODE": "ignore", **changes}

    def run_tool(self, tool: str, *arguments: str, **environment: str):
        command = [str(TOOLS / tool), *arguments]
        if tool.endswith(".py"):
            command.insert(0, sys.executable)
        return subprocess.run(command, env=self.environment(**environment), cwd=self.repo,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                              timeout=60)

    def report(self, *arguments: str, **environment: str) -> str:
        """Runs the reporter on the latest run and returns what it prints."""
        result = self.run_tool("crash_reporter.py", "report", "--latest", *arguments, **environment)
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout

    def assert_filed(self, titles: list[str], output: str) -> None:
        filed = [request["title"] for request in self.github()["requests"]]
        self.assertEqual(filed, titles, f"Titles of the issues sent to GitHub. Output:\n{output}")

    # What is filed -----------------------------------------------------------------------------

    def test_crash_is_filed_once_with_everything_to_reproduce_it(self):
        data = crash_report("donner::Parser::parse(char const*, unsigned long)")
        self.add_run(data)
        output = self.report()
        self.assert_filed(
            ["Fuzzing crash: parser_fuzzer - heap-buffer-overflow in donner::Parser::parse"],
            output)

        issue = self.github()["requests"][0]
        self.assertEqual((issue["labels"], issue["type"]), (["crash"], "Bug"))
        self.assertIn(base64.b64encode(data.encode()).decode(), issue["body"],
                      "the input is missing")
        self.assertIn(self.git("rev-parse", "HEAD"), issue["body"], "the commit is missing")
        self.assertIn(LABEL, issue["body"], "the fuzzer is missing")
        for private in (str(self.root), "/build/", "0x12", "==12=="):
            self.assertNotIn(private, issue["title"] + issue["body"])

        self.add_run(data)
        self.assertEqual(len(self.github()["requests"]), 1)
        output = self.report()
        self.assertEqual(len(self.github()["requests"]), 1, f"The crash was filed again:\n{output}")

    def test_reports_name_the_fault_and_the_function(self):
        cases = {
            "segmentation fault": (
                crash_report("donner::Foo::bar()",
                             error="AddressSanitizer: SEGV on unknown address"),
                "SEGV in donner::Foo::bar"),
            "check inside the library": (
                crash_report("__sanitizer_print_stack_trace", "fuzzer::PrintStackTrace()",
                             "__pthread_kill_implementation", "gsignal", "abort",
                             "__gnu_cxx::__verbose_terminate_handler()", "std::terminate()",
                             "donner::Foo::bar()",
                             error="libFuzzer: deadly signal"),
                "deadly-signal in donner::Foo::bar"),
            "check inside the fuzzer": (
                crash_report("fuzzer::PrintStackTrace()", "abort",
                             error="libFuzzer: deadly signal"),
                "deadly-signal in LLVMFuzzerTestOneInput"),
            "undefined behavior": (
                "donner/Foo.cc:5:1: runtime error: signed integer overflow: 1 + 2\n"
                "    #0 0x1 in donner::Foo::bar(int) donner/Foo.cc:5:1\n"
                "SUMMARY: UndefinedBehaviorSanitizer: undefined-behavior\n",
                "undefined-behavior in donner::Foo::bar"),
            "anonymous namespace": (
                crash_report("donner::(anonymous namespace)::Foo::operator()(int) const"),
                "heap-buffer-overflow in donner::(anonymous namespace)::Foo::operator()"),
        }
        self.add_run(*[data for data, _ in cases.values()])
        output = self.report()
        titles = [request["title"] for request in self.github()["requests"]]
        for name, (_, expected) in cases.items():
            with self.subTest(name):
                self.assertIn(f"Fuzzing crash: parser_fuzzer - {expected}", titles, output)

    def test_inputs_for_the_same_crash_make_one_issue(self):
        report = crash_report("abort", "donner::Foo::bar()", error="libFuzzer: deadly signal")
        self.add_run("first input\n" + report, "second input\n" + report)
        output = self.report()
        self.assert_filed(["Fuzzing crash: parser_fuzzer - deadly-signal in donner::Foo::bar"],
                          output)

    def test_crashes_in_two_functions_of_an_anonymous_namespace_make_two_issues(self):
        self.add_run(crash_report("donner::(anonymous namespace)::first(int)"),
                     crash_report("donner::(anonymous namespace)::second(int)"))
        output = self.report()
        prefix = "Fuzzing crash: parser_fuzzer - heap-buffer-overflow in donner::"
        self.assert_filed([prefix + "(anonymous namespace)::first",
                           prefix + "(anonymous namespace)::second"], output)

    def test_two_configurations_file_at_most_five_issues_together(self):
        self.set_fuzzers(parser_fuzzer="built", other_fuzzer="geode")
        # An earlier trigger has used up its own limit.
        (self.state / "known_crashes.json").write_text(json.dumps(
            {str(i): {"issue_url": "https://example.invalid", "batch": "1"} for i in range(5)}))
        outputs = []
        for name, configuration in (("parser_fuzzer", "default"), ("other_fuzzer.geode", "geode")):
            run = self.add_run(*[crash_report(f"donner::{configuration}{i}()") for i in range(3)],
                               name=name, configuration=configuration)
            outputs.append(self.report("--run-dir", str(run), "--batch=2"))
        prefix = "heap-buffer-overflow in donner::"
        self.assert_filed(
            [f"Fuzzing crash: parser_fuzzer - {prefix}default{i}" for i in range(3)] +
            [f"Fuzzing crash: other_fuzzer.geode - {prefix}geode{i}" for i in range(2)],
            "".join(outputs))
        self.assertEqual(outputs[1].count("kept here: 5 issues per run"), 1, outputs[1])

    def test_dry_run_prints_the_issue_and_does_not_contact_github(self):
        self.set_github(offline=True)
        self.add_run(crash_report("donner::Foo::bar()"))
        output = self.report("--dry-run")
        self.assertIn("heap-buffer-overflow in donner::Foo::bar", output)
        self.assertIn("base64.b64decode", output)
        self.assert_filed([], output)

    # What is not filed -------------------------------------------------------------------------

    def test_input_that_the_fuzzer_accepts_is_not_filed(self):
        self.add_run("<svg/>")
        self.assert_filed([], self.report())

    def test_failure_to_start_is_not_filed(self):
        self.script(self.fuzzer, "#!/bin/sh\necho 'shared library missing' >&2\nexit 127\n")
        self.add_run("<svg/>")
        self.assert_filed([], self.report())

    def test_crash_of_another_commit_is_not_filed(self):
        self.add_run(crash_report("donner::Foo::bar()"))
        self.commit()
        self.assert_filed([], self.report())

    def test_crash_of_another_binary_is_not_filed(self):
        self.add_run(crash_report("donner::Foo::bar()"))
        self.script(self.fuzzer, FAKE_FUZZER + "# built again\n")
        self.assert_filed([], self.report())

    def test_crash_without_the_sandbox_is_not_filed(self):
        self.add_run(crash_report("donner::Foo::bar()"))
        output = self.report(FUZZ_SANDBOX="0")
        self.assert_filed([], output)
        self.assertIn("base64.b64decode", self.report("--dry-run", FUZZ_SANDBOX="0"),
                      "a person must be able to file the crash")

    def test_link_in_the_crash_folder_is_not_published(self):
        private = self.root / "private"
        private.write_text(crash_report("donner::Foo::bar()"))
        run = self.add_run()
        (run / "parser_fuzzer" / "crashes" / "crash-link").symlink_to(private)
        self.assert_filed([], self.report())

    def test_input_with_private_or_too_much_data_stays_here(self):
        inputs = {"credential": "password=abc", "key": "-----BEGIN PRIVATE KEY-----",
                  "local_path": str(self.home), "size": "a" * (24 * 1024),
                  **{f"{folder}_folder": f"/{folder}/somebody/file" for folder in ("home", "Users")}}
        self.add_run(*[f"{extra}\n" + crash_report(f"donner::{name}()")
                       for name, extra in inputs.items()])
        output = self.report()
        self.assert_filed([], output)
        self.assertEqual(output.count("kept here"), len(inputs), output)

    def test_crash_that_differs_between_replays_is_not_filed(self):
        self.script(self.fuzzer, FAKE_FUZZER_START + """
count="$(dirname "$0")/count"
echo >> "$count"
echo "==1==ERROR: AddressSanitizer: SEGV on unknown address" >&2
echo "    #0 0x1 in donner::function$(grep -c '' "$count")() /file.cc:1" >&2
exit 77
""")
        self.add_run("input")
        output = self.report()
        self.assert_filed([], output)
        self.assertEqual((self.fuzzer.parent / "count").read_text(), "\n\n", "replays")

    def test_timeouts_and_lack_of_memory_are_not_filed(self):
        run = self.add_run()
        for name in ("timeout-1", "oom-1"):
            (run / "parser_fuzzer" / "crashes" / name).write_text(
                crash_report("donner::Foo::bar()"))
        output = self.report()
        self.assert_filed([], output)
        self.assertEqual(output.count("is not reported automatically"), 2, output)

    def test_crash_with_an_issue_is_not_filed_again_without_the_ledger(self):
        self.add_run(crash_report("donner::first()"), crash_report("donner::second()"))
        self.report()
        issues = self.github()["issues"]
        self.assertEqual(len(issues), 2)
        issues[1]["state"] = "closed"
        self.set_github(issues=issues, requests=[])
        (self.state / "known_crashes.json").unlink()
        output = self.report()
        self.assert_filed([], output)
        for issue in issues:
            self.assertIn(issue["url"], output, f"the {issue['state']} issue is not named")

    def test_nothing_is_filed_when_the_known_issues_cannot_be_read(self):
        self.add_run(crash_report("donner::Foo::bar()"))
        self.set_github(offline=True)
        output = self.report()
        self.assertIn("Nothing filed", output)
        self.set_github(offline=False)
        self.report()
        self.assertEqual(len(self.github()["requests"]), 1, "a later run must file the crash")

    def let_an_hour_pass(self, function: str) -> None:
        """Makes the request for the crash in `function` old."""
        ledger = self.state / "known_crashes.json"
        known = json.loads(ledger.read_text())
        [entry] = [entry for entry in known.values() if entry["top_frame"] == function]
        entry["pending"] = "2026-01-01T00:00:00+00:00"
        ledger.write_text(json.dumps(known))

    def check_that_a_request_is_repeated_only_later(self, answer: str) -> None:
        self.set_github(answer=answer)
        self.add_run(crash_report("donner::first()"), crash_report("donner::second()"))
        self.report()
        self.let_an_hour_pass("donner::first")
        self.set_github(answer="url")
        output = self.report()
        prefix = "Fuzzing crash: parser_fuzzer - heap-buffer-overflow in donner::"
        self.assert_filed([prefix + "first", prefix + "second", prefix + "first"], output)

    def test_request_with_an_error_is_repeated_only_later(self):
        self.check_that_a_request_is_repeated_only_later("error")

    def test_request_without_an_answer_is_repeated_only_later(self):
        self.check_that_a_request_is_repeated_only_later("nothing")

    def test_request_with_a_lost_answer_is_not_repeated(self):
        self.add_run(crash_report("donner::first()"))
        self.set_github(answer="lost")
        self.report()
        self.let_an_hour_pass("donner::first")
        self.set_github(answer="url")
        output = self.report()
        self.assertEqual(len(self.github()["requests"]), 1, f"Filed twice:\n{output}")
        self.assertIn(self.github()["issues"][0]["url"], output, "the issue is not named")

    # Credentials and the sandbox ---------------------------------------------------------------

    def test_build_and_fuzzers_do_not_get_the_token(self):
        for sandbox in ("0", "1"):
            with self.subTest(FUZZ_SANDBOX=sandbox):
                self.add_run(crash_report("donner::Foo::bar()"))
                self.report(FUZZ_SANDBOX=sandbox)
                seen = (self.log / "tokens").read_text() + (
                    self.fuzzer.parent / "tokens").read_text()
                self.assertIn("fuzzer none", seen)
                self.assertNotIn(TOKEN, seen)

    def test_missing_sandbox_is_not_replaced_by_none(self):
        self.add_run(crash_report("donner::Foo::bar()"))
        (self.bin / "bwrap").unlink()
        for tool in ("bash", "sh", "git", "env", "dirname", "cat", "cp", "grep"):
            (self.bin / tool).symlink_to(shutil.which(tool))
        output = self.report(PATH=str(self.bin))
        self.assert_filed([], output)
        self.assertFalse((self.fuzzer.parent / "tokens").exists(), "the fuzzer ran unprotected")

    def test_sandbox_hides_the_home_folder_processes_and_network(self):
        bubblewrap = shutil.which("bwrap")
        if not bubblewrap or subprocess.run(
                [bubblewrap, "--unshare-all", "--ro-bind", "/", "/", "true"],
                capture_output=True).returncode:
            self.skipTest("bubblewrap is missing or may not create a sandbox here")
        (self.bin / "bwrap").unlink()
        (self.bin / "bwrap").symlink_to(bubblewrap)
        (self.home / "secret").write_text("secret")
        # Only shell builtins: a command that the sandbox hides would find nothing.
        self.script(self.fuzzer, FAKE_FUZZER_START + f"""
seen=Nothing
[ -e "{self.home}/secret" ] && seen="$seen"Home
[ -e "{self.repo}/.git/config" ] && seen="$seen"Git
[ -e /proc/{os.getpid()} ] && seen="$seen"Processes
mapfile -t net < /proc/net/dev
[ "${{#net[@]}}" -gt 3 ] && seen="$seen"Network
{{ : > "{self.repo}/written"; }} 2>/dev/null && seen="$seen"Writes
echo "==1==ERROR: AddressSanitizer: SEGV on unknown address" >&2
echo "    #0 0x1 in donner::saw$seen() /file.cc:1" >&2
exit 77
""")
        self.add_run("input")
        output = self.report()
        self.assert_filed(["Fuzzing crash: parser_fuzzer - SEGV in donner::sawNothing"], output)

    # The corpus --------------------------------------------------------------------------------

    def minimize(self, **patches) -> tuple[dict, list[str]]:
        """Merges a run into a corpus that holds "old", and returns the result and the corpus."""
        corpus = self.root / "corpus" / "parser_fuzzer"
        corpus.mkdir(parents=True)
        (corpus / "old").write_text("old")
        run = self.root / "run"
        run.mkdir()
        (run / "new").write_text("new")
        (self.fuzzer.parent / "found").write_text("new")
        target = FuzzerTarget(label=LABEL, name="parser_fuzzer", binary_path=self.fuzzer)
        with mock.patch.dict(os.environ, {"FUZZ_SANDBOX": "0"}), mock.patch.multiple(
                "manage_corpus", **patches) if patches else mock.patch.dict(os.environ):
            try:
                status = minimize_target(target, run, corpus.parent)
            except (OSError, subprocess.SubprocessError) as error:
                status = {"status": f"raised {error!r}"}
        return status, sorted(path.name for path in corpus.iterdir())

    def test_merge_replaces_the_corpus(self):
        status, files = self.minimize()
        self.assertEqual(files, ["seed"], status)

    def test_full_disk_keeps_the_old_corpus(self):
        full = mock.Mock(wraps=shutil)
        full.copy2.side_effect = OSError("No space left on device")
        status, files = self.minimize(shutil=full)
        self.assertEqual(files, ["old"], status)
        self.assertIn("No space left", status["status"])
        self.assertNotIn("raised", status["status"], "one full corpus stops all the others")

    def test_slow_merge_keeps_the_old_corpus_and_goes_on(self):
        slow = mock.Mock(wraps=subprocess, TimeoutExpired=subprocess.TimeoutExpired)
        slow.run.side_effect = subprocess.TimeoutExpired("fuzzer", 300)
        status, files = self.minimize(subprocess=slow)
        self.assertEqual(files, ["old"], status)
        self.assertEqual(status["status"], "error (TimeoutExpired)")

    # The trigger -------------------------------------------------------------------------------

    def set_found(self, data: str) -> None:
        """The next soak leaves `data` as a crash input."""
        (self.fuzzer.parent / "found").write_text(data)

    def test_trigger_reports_a_crash_and_remembers_the_commit(self):
        self.set_found(crash_report("donner::Foo::bar()"))
        result = self.run_tool("trigger_fuzz.sh")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assert_filed(
            ["Fuzzing crash: parser_fuzzer - heap-buffer-overflow in donner::Foo::bar"],
            result.stdout)
        self.assertEqual((self.state / "last_run_commit").read_text().strip(),
                         self.git("rev-parse", "HEAD"))

    def test_trigger_does_not_change_the_checkout(self):
        self.git("checkout", "-q", "-b", "work")
        self.commit()
        before = self.git("rev-parse", "HEAD")
        self.set_found("fine")
        result = self.run_tool("trigger_fuzz.sh")
        self.assertEqual((self.git("branch", "--show-current"), self.git("rev-parse", "HEAD")),
                         ("work", before), result.stdout)

    def test_trigger_refuses_a_checkout_with_changes(self):
        (self.repo / "changed").write_text("not committed")
        result = self.run_tool("trigger_fuzz.sh", "--force")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("local changes", result.stdout)
        self.assertFalse((self.state / "runs").exists(), result.stdout)

    def test_trigger_reports_crashes_when_fuzzing_fails(self):
        self.set_found(crash_report("donner::Foo::bar()"))
        self.script(self.bin / "python3", f"""#!/bin/sh
"{sys.executable}" "$@" || exit
case "$1" in *run_continuous_fuzz.py) exit 3 ;; esac
""")
        result = self.run_tool("trigger_fuzz.sh", "--force")
        self.assert_filed(
            ["Fuzzing crash: parser_fuzzer - heap-buffer-overflow in donner::Foo::bar"],
            result.stdout)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertFalse((self.state / "last_run_commit").exists(),
                         "a failed run must not count as done for its commit")

    def test_only_one_trigger_runs(self):
        with open(self.state / "trigger.lock", "w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            result = self.run_tool("trigger_fuzz.sh", "--force", "--dry-run")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("Another trigger is running", result.stdout)
        self.assertNotIn("would start fuzzing", result.stdout)

    def run_fuzzers(self) -> tuple[subprocess.CompletedProcess, dict]:
        """A soak without crashes, and its report. An empty report if there was no soak."""
        self.set_found("fine")
        result = self.run_tool("run_continuous_fuzz.py", "--fuzzer-time=5")
        reports = list((self.state / "runs").glob("*/run_report.json"))
        return result, json.loads(reports[0].read_text()) if reports else {}

    def test_fuzzers_of_another_configuration_are_named_and_the_others_run(self):
        self.set_fuzzers(first_fuzzer="built", other_fuzzer="incompatible", last_fuzzer="built")
        result, report = self.run_fuzzers()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual([fuzzer["name"] for fuzzer in report.get("fuzzers", [])],
                         ["first_fuzzer", "last_fuzzer"], "the old binary must not run")
        self.assertEqual(report["skipped"], ["other_fuzzer"])
        self.assertIn("cannot be built in this configuration: other_fuzzer", result.stdout)

    def test_fuzzer_with_a_build_error_fails_the_run_but_the_others_run(self):
        self.set_fuzzers(first_fuzzer="built", broken_fuzzer="broken")
        result, report = self.run_fuzzers()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertEqual({fuzzer["name"]: fuzzer["exit_reason"] for fuzzer in report.get("fuzzers", [])},
                         {"broken_fuzzer": "no_binary", "first_fuzzer": "completed"}, result.stdout)
        self.assertIn("not built: //donner/test:broken_fuzzer_bin", result.stdout)

    def test_dry_run_with_a_build_error_fails(self):
        self.set_fuzzers(first_fuzzer="built", broken_fuzzer="broken")
        result = self.run_tool("run_continuous_fuzz.py", "--dry-run")
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertRegex(result.stdout, r"Would run the following fuzzers:\n  first_fuzzer -> .*\n$")

    def test_run_of_another_configuration_has_its_own_fuzzers_and_corpus(self):
        self.set_fuzzers(first_fuzzer="built", other_fuzzer="geode")
        self.set_found("fine")
        corpora = self.state / "corpus"
        for name in ("other_fuzzer", "other_fuzzer.geode"):
            (corpora / name).mkdir(parents=True)
            (corpora / name / "old").write_text("old")
        result = self.run_tool("run_continuous_fuzz.py", "--configuration=geode",
                               "--fuzzer-time=5", "--minimize")
        self.assertEqual(result.returncode, 0, result.stdout)
        [path] = (self.state / "runs").glob("*/run_report.json")
        report = json.loads(path.read_text())
        self.assertEqual(report["configuration"], "geode")
        self.assertEqual([fuzzer["name"] for fuzzer in report["fuzzers"]], ["other_fuzzer.geode"])
        self.assertEqual(report["skipped"], [])
        self.assertEqual(sorted(str(path.relative_to(corpora)) for path in corpora.glob("*/*")),
                         ["other_fuzzer.geode/seed", "other_fuzzer/old"], result.stdout)

    def test_crash_of_another_configuration_is_filed_with_it(self):
        self.set_fuzzers(other_fuzzer="geode")
        self.set_found(crash_report("donner::Foo::bar()"))
        self.run_tool("run_continuous_fuzz.py", "--configuration=geode", "--fuzzer-time=5")
        output = self.report()
        self.assert_filed(
            ["Fuzzing crash: other_fuzzer.geode - heap-buffer-overflow in donner::Foo::bar"],
            output)
        self.assertIn("bazel build --config=geode --config=asan-fuzzer "
                      "//donner/test:other_fuzzer_bin", self.github()["requests"][0]["body"])

    def test_trigger_reports_each_configuration_by_itself_with_one_limit(self):
        # Records the calls of the tools, and lets the first configuration fail.
        calls = self.log / "calls"
        self.script(self.bin / "python3", f"""#!/bin/sh
echo "$@" >> "{calls}"
[ "$2" != --configuration=default ]
""")
        batches = []
        for _ in range(2):
            calls.unlink(missing_ok=True)
            result = self.run_tool("trigger_fuzz.sh", "--force", FUZZ_CONFIGURATIONS="default geode")
            self.assertEqual(result.returncode, 1, result.stdout)
            pattern = (r".*run_continuous_fuzz.py --configuration=(\S+) .*--output-dir=(\S+).*\n"
                       r".*crash_reporter.py report --run-dir=(\S+) --batch=(\S+)\n")
            steps = re.findall(pattern, calls.read_text())
            self.assertEqual([step[0] for step in steps], ["default", "geode"], calls.read_text())
            for configuration, fuzzed, reported, _ in steps:
                self.assertEqual(reported, fuzzed, f"the report of {configuration} is for its run")
            self.assertNotEqual(steps[0][1], steps[1][1])
            self.assertEqual(steps[0][3], steps[1][3], "both reports must share one limit")
            batches.append(steps[0][3])
        self.assertNotEqual(*batches, "the next trigger must have a limit of its own")

    def fuzz_in_turn(self, *arguments: str) -> list[str]:
        """A run with one fuzzer at a time. Returns the fuzzers in the order of the run."""
        result = self.run_tool("run_continuous_fuzz.py", "--workers=1", "--fuzzer-time=5", *arguments)
        self.assertEqual(result.returncode, 0, result.stdout)
        return re.findall(r"^\[\d+/\d+\] (\w+):", result.stdout, re.MULTILINE)

    def test_fuzzers_that_waited_longest_run_first(self):
        self.set_fuzzers(a_fuzzer="built", b_fuzzer="built", c_fuzzer="built")
        self.set_found("fine")
        turns = self.state / "last_turns"
        turns.mkdir()
        for name, time in {"a_fuzzer": 200, "b_fuzzer": 100}.items():
            (turns / name).touch()
            os.utime(turns / name, (time, time))
        self.assertEqual(self.fuzz_in_turn("--filter=b_"), ["b_fuzzer"])
        self.assertEqual(self.fuzz_in_turn(), ["c_fuzzer", "a_fuzzer", "b_fuzzer"],
                         "first the one that never ran, last the one that has just run")

    def test_fuzzer_without_time_keeps_its_place(self):
        self.set_fuzzers(a_fuzzer="built", b_fuzzer="built")
        self.set_found("fine")
        # Less than a whole second is left when the first fuzzer would start, so none starts.
        self.fuzz_in_turn("--filter=a_", "--max-total-time=1")
        self.assertFalse(list((self.state / "runs").glob("*/a_fuzzer")), "the fuzzer ran")
        self.assertEqual(self.fuzz_in_turn(), ["a_fuzzer", "b_fuzzer"])

    def test_run_without_any_fuzzer_fails(self):
        for state in ("broken", "incompatible"):
            with self.subTest(state):
                self.set_fuzzers(only_fuzzer=state)
                result, report = self.run_fuzzers()
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertEqual(report, {})
                self.assertIn("No fuzzer to run", result.stdout)

    def test_run_fails_when_a_fuzzer_does_not_start(self):
        self.script(self.fuzzer, "#!/bin/sh\nexit 127\n")
        result = self.run_tool("run_continuous_fuzz.py", "--fuzzer-time=5")
        self.assertEqual(result.returncode, 1, result.stdout)


if __name__ == "__main__":
    unittest.main()
