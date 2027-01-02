"""Workflow runs are cancelled only when a newer run or the end of a pull request replaces them.

A cancelled run leaves no verdict for the commit it was testing, so a failure it would have found
surfaces later, somewhere else. That loss is acceptable for exactly three kinds of run:

- A pull_request run for a commit that is no longer its pull request's head, because the new
  head's run replaces it and the old commit can no longer merge.
- A pull_request run of a merged or closed pull request, because its verdict can no longer stop a
  merge, and a change merged into main is tested again by the push.
- A run of a push to main that has not started its work yet, in a workflow that checks the whole
  tree. The run of the newer push checks the older change too. A run first waits two minutes for
  more merges, in the step that calls tools/ci/main_settle.py. After that it always finishes.

main_settle.yml cancels the runs in that step. It is the only workflow that cancels runs through the
API. Two GitHub settings cancel runs as well:

- `cancel-in-progress: true` (or an expression) cancels the running run of the same group.
- Any concurrency group shared between runs also cancels a run that is still queued in that group
  when a newer one arrives, even with `cancel-in-progress: false`.

So every `cancel-in-progress` is the literal `false`, the head-commit setting below, or the setting
of pr_closed.yml, whose jobs join the head-commit groups of the pull request that closed, and
every concurrency group is unique per run, the head-commit group, or listed below with the reason
a shared group is wanted.

The head-commit setting shares one group per workflow and pull request among the events that carry
a new or restored head commit (opened, synchronize, reopened), and cancels only for them. Every
other run gets a group keyed on its own run ID and `cancel-in-progress` false: pushes to other
branches, schedules, dispatches, releases, label and edit events, and main.yml called from
pr_base_change.yml for an `edited` event (a called workflow sees its caller's event). Pushes to main
do too in the workflows of EVERY_MAIN_PUSH_WORKFLOWS. An edit therefore never cancels a current-head
run. tools/ci_pull_request_events_tests.py evaluates the expressions for each of those events.

The continuous main setting adds one more shared group, for pushes to main: one run at a time, and
the newest push waits. A rerun (attempt 2 or later) keeps a group of its own. In the shared group it
would replace the waiting run of the newest commit, and a release needs a run of its exact commit.

A group counts as unique only when it contains `github.run_id` and no `&&` or `||`: a conditional
group can be unique for some events and shared for others, so it must be listed.
Allowlist entries that no longer match fail too, so the lists only shrink.
"""

from pathlib import Path
import re
import unittest

from python.runfiles import runfiles
from tools.ci import main_settle

# Pull request activity types that carry a new or restored head commit.
HEAD_COMMIT_ACTIONS = ("opened", "synchronize", "reopened")

_IS_HEAD_COMMIT_EVENT = "github.event_name == 'pull_request' && (%s)" % " || ".join(
    "github.event.action == '%s'" % action for action in HEAD_COMMIT_ACTIONS)

# The only cancelling concurrency setting, character for character, at workflow level.
HEAD_COMMIT_GROUP = (
    "${{ %s && format('ci-{0}-pr-{1}', github.workflow, github.event.pull_request.number) || "
    "format('ci-{0}-{1}', github.workflow, github.run_id) }}" % _IS_HEAD_COMMIT_EVENT)
HEAD_COMMIT_CANCEL = "${{ %s }}" % _IS_HEAD_COMMIT_EVENT

# The same setting for a workflow that also runs on main, with one group for all pushes to main.
CONTINUOUS_MAIN_GROUP = HEAD_COMMIT_GROUP.replace(
    " || format('ci-{0}-{1}'",
    " || github.event_name == 'push' && github.ref == 'refs/heads/main' && "
    "github.run_attempt == '1' && format('ci-{0}-main', github.workflow) || format('ci-{0}-{1}'")
CONTINUOUS_MAIN_WORKFLOWS = {"cmake.yml", "codeql.yml", "gcc_consumer.yml", "main.yml"}

# Workflows that run for every push to main, and why none of those runs may be skipped.
EVERY_MAIN_PUSH_WORKFLOWS = {
    "badges.yaml": "Takes seconds.",
    "build_docs.yaml": "Takes two minutes and builds the site that deploy_docs.yaml publishes.",
    "lint.yml": "Lints only the files that changed since the previous push.",
    "main_settle.yml": "Takes seconds and cancels the older runs that still wait for more merges.",
}

# Pull request CI workflows that cancel the runs of a superseded head, by file name.
SUPERSEDED_HEAD_WORKFLOWS = {
    "bcr_preflight.yml",
    "cmake.yml",
    "editor_wasm.yml",
    "gcc_consumer.yml",
    "lint.yml",
    "main.yml",
    "sanitizers-pr.yml",
}

# The workflow that cancels the runs of a closed pull request, and its exact job-level setting. Each
# job stands in for one superseded-head workflow, by name.
CLOSED_WORKFLOW = "pr_closed.yml"
CLOSED_GROUP = "ci-${{ matrix.workflow }}-pr-${{ github.event.pull_request.number }}"

# The step in which a run for a push to main waits for more merges, character for character, and the
# workflow that cancels the runs in it. RERUN_WORKFLOW is the only other one that may change runs.
SETTLE_STEP = """\
      - name: Wait for more merges
        if: github.event_name == 'push' && github.ref == 'refs/heads/main' && github.run_attempt == '1'
        env:
          GH_TOKEN: ${{ github.token }}
        run: python3 tools/ci/main_settle.py wait
"""
SETTLE_WORKFLOW = "main_settle.yml"
RERUN_WORKFLOW = "rerun_runner_loss.yml"

# Triggers whose runs must never share the head-commit group: publication and privileged runs.
_FORBIDDEN_TRIGGERS = ("release", "pull_request_target", "workflow_run")

# Concurrency groups shared between runs, keyed by (file name, group expression).
SHARED_GROUPS = {
    (CLOSED_WORKFLOW, CLOSED_GROUP):
        "Joins the head-commit groups of a pull request that was merged or closed.",
    ("deploy_docs.yaml", "pages-publish"):
        "Serializes manual and automatic publication of the one complete Pages site; the latest "
        "request supersedes a queued older one while the active transaction remains uncancelled.",
    ("publish_bcr.yml", "bcr-publication"):
        "Serializes manual BCR submissions, which push to one fork; a queued dispatch that a "
        "third one replaces is re-run by hand.",
    ("publish_signed_release.yml", "publish-signed-release"):
        "One signed publication at a time.",
    ("release.yml", "release-${{ github.event.release.tag_name }}"):
        "One publication per release tag.",
    ("rerun_runner_loss.yml",
     "rerun-runner-loss-${{ github.event.workflow_run.id || inputs.run_id }}"):
        "At most one rerun decision per CI run it inspects.",
}

# Workflow-level (column 0) and job-level (column 4) settings. Deeper lines, such as a script line
# inside a `run: |` block, are not settings.
_CONCURRENCY = re.compile(r"^(?P<indent>(?:    )?)concurrency:(?P<inline>[^\n]*)\n", re.MULTILINE)


def _scalar(value):
    """A plain YAML scalar without a trailing comment or surrounding quotes."""
    value = re.sub(r"\s+#.*$", "", value).strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "'\"":
        value = value[1:-1]
    return value


def _settings(workflow):
    """Yields (group, cancel-in-progress or None) for each concurrency setting in `workflow`."""
    for match in _CONCURRENCY.finditer(workflow):
        inline = _scalar(match.group("inline"))
        if inline.startswith("{"):
            raise ValueError("flow-mapping concurrency settings are not supported: " + inline)
        if inline:
            yield inline, None
            continue
        values = {}
        indent = len(match.group("indent"))
        for line in workflow[match.end():].splitlines():
            stripped = line.strip()
            if not stripped or stripped.startswith("#"):
                continue
            if len(line) - len(line.lstrip(" ")) <= indent:
                break
            key, _, value = stripped.partition(":")
            values[key] = _scalar(value)
        yield values.get("group"), values.get("cancel-in-progress")


def _standard_group(name):
    """Return the shared group that this file requires of a workflow, or None."""
    if name in CONTINUOUS_MAIN_WORKFLOWS:
        return CONTINUOUS_MAIN_GROUP
    return HEAD_COMMIT_GROUP if name in SUPERSEDED_HEAD_WORKFLOWS else None


def _unique_per_run(group):
    return "github.run_id" in group and "&&" not in group and "||" not in group


def _triggers(workflow):
    """The `on:` block, up to the next top-level key (a column-0 comment does not end it)."""
    block = ("\n" + workflow).split("\non:\n", 1)[1]
    return re.split(r"\n(?=[^\s#])", block, maxsplit=1)[0] + "\n"


def _pull_request_types(triggers):
    """The pull_request `types` list, the default list when unset, or None without the trigger."""
    match = re.search(r"(?m)^  pull_request:\n((?:(?:(?:    |  #|#).*|[ \t]*)\n)*)", triggers)
    if not match:
        return None
    lines = [re.sub(r"\s+#.*$", "", line) for line in match.group(1).splitlines()]
    declared = [line for line in lines if re.match(r"^\s+types:", line)]
    if not declared:
        return list(HEAD_COMMIT_ACTIONS)
    # Fail closed on any `types` form this reader does not parse, such as a block list.
    types = re.fullmatch(r"    types:\s*\[(.*)\]\s*", declared[0])
    if len(declared) != 1 or not types:
        raise ValueError("unsupported pull_request types: %r" % declared)
    return [value.strip() for value in types.group(1).split(",")]


class ConcurrencyPolicyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        workflows = Path(runfiles.Create().Rlocation("donner/.github/workflows/main.yml")).parent
        cls.workflows = {path.name: path.read_text(encoding="utf-8")
                         for path in sorted(workflows.iterdir())
                         if path.suffix in (".yml", ".yaml")}
        assert len(cls.workflows) > 10, sorted(cls.workflows)

    def test_only_superseded_head_workflows_cancel_runs(self):
        cancelling = set()
        for name, workflow in self.workflows.items():
            for _, cancel in _settings(workflow):
                if cancel not in (None, "false"):
                    cancelling.add(name)
        self.assertEqual(cancelling, SUPERSEDED_HEAD_WORKFLOWS | {CLOSED_WORKFLOW})

    def test_a_closed_pull_request_cancels_exactly_the_superseded_head_workflows(self):
        workflow = self.workflows[CLOSED_WORKFLOW]
        self.assertEqual(list(_settings(workflow)), [(CLOSED_GROUP, "true")])
        # No other event may reach the cancelling jobs, and they need no token.
        self.assertEqual(re.findall(r"(?m)^  (\w+):", _triggers(workflow)), ["pull_request"])
        self.assertEqual(_pull_request_types(_triggers(workflow)), ["closed"])
        self.assertIn("\npermissions: {}\n", workflow)

        matrix = re.search(r"(?m)^        workflow:\n((?:          - .+\n)+)", workflow)
        self.assertIsNotNone(matrix, "the matrix lists the workflow names")
        listed = re.findall(r"- (.+)", matrix.group(1))
        names = [re.match(r"name: (.+)\n", self.workflows[name]).group(1)
                 for name in SUPERSEDED_HEAD_WORKFLOWS]
        self.assertEqual(sorted(listed), sorted(names))

        # The group a job joins is the one the workflow's own pull request runs use.
        head_group = re.search(r"format\('(ci-[^']+-pr-[^']+)'", HEAD_COMMIT_GROUP).group(1)
        self.assertEqual(
            head_group.replace("{0}", "${{ matrix.workflow }}")
            .replace("{1}", "${{ github.event.pull_request.number }}"), CLOSED_GROUP)

    def test_superseded_head_workflows_use_exactly_the_head_commit_setting(self):
        for name in sorted(SUPERSEDED_HEAD_WORKFLOWS):
            with self.subTest(workflow=name):
                workflow = self.workflows[name]
                self.assertEqual(list(_settings(workflow)),
                                 [(_standard_group(name), HEAD_COMMIT_CANCEL)])
                self.assertIn("\nconcurrency:\n  group: ", workflow,
                              "the setting must be workflow-level, not job-level")

    def test_every_workflow_on_main_pushes_is_continuous_or_has_a_reason(self):
        on_main = {name for name, workflow in self.workflows.items()
                   if re.search(r"(?m)^  push:", _triggers(workflow))}
        self.assertEqual(on_main, CONTINUOUS_MAIN_WORKFLOWS | set(EVERY_MAIN_PUSH_WORKFLOWS))
        for name in sorted(CONTINUOUS_MAIN_WORKFLOWS):
            with self.subTest(workflow=name):
                cancel = HEAD_COMMIT_CANCEL if name in SUPERSEDED_HEAD_WORKFLOWS else "false"
                self.assertEqual(list(_settings(self.workflows[name])),
                                 [(CONTINUOUS_MAIN_GROUP, cancel)])

    def test_continuous_runs_wait_for_more_merges_before_their_work(self):
        self.assertEqual(set(main_settle.WORKFLOWS), CONTINUOUS_MAIN_WORKFLOWS)
        for name in sorted(CONTINUOUS_MAIN_WORKFLOWS):
            with self.subTest(workflow=name):
                workflow = self.workflows[name]
                self.assertEqual(workflow.count(SETTLE_STEP), 1)
                # Nothing but checkouts comes before the wait in its job.
                job = workflow[:workflow.index(SETTLE_STEP)].rsplit("\n    steps:\n", 1)[1]
                self.assertEqual(set(re.findall(r"(?m)^ +(?:- )?(?:run|uses): ([^@\n]+)", job)),
                                 {"actions/checkout"})

    def test_only_the_settle_workflow_cancels_runs_through_the_api(self):
        settle = self.workflows[SETTLE_WORKFLOW]
        self.assertEqual(re.findall(r"(?m)^  (\w+):", _triggers(settle)), ["push"])
        self.assertIn("  push:\n    branches: [main]\n", _triggers(settle))
        self.assertIn("    if: github.run_attempt == '1'\n", settle)
        self.assertEqual({name for name, workflow in self.workflows.items()
                          if re.search(r"(?m)^ +actions: write\b", workflow)},
                         {SETTLE_WORKFLOW, RERUN_WORKFLOW})
        self.assertEqual({name for name, workflow in self.workflows.items()
                          if "main_settle.py cancel" in workflow}, {SETTLE_WORKFLOW})

    def test_superseded_head_workflows_run_pull_requests_only_on_head_commits(self):
        # Other activity types already get a group of their own; restricting the triggers keeps
        # the cancelling surface to head-commit events, so this is defense in depth.
        for name in sorted(SUPERSEDED_HEAD_WORKFLOWS):
            with self.subTest(workflow=name):
                triggers = _triggers(self.workflows[name])
                types = _pull_request_types(triggers)
                self.assertIsNotNone(types, "a superseded-head workflow runs on pull_request")
                self.assertLessEqual(set(types), set(HEAD_COMMIT_ACTIONS))
                for trigger in _FORBIDDEN_TRIGGERS:
                    self.assertNotRegex(triggers, r"(?m)^  %s:" % trigger)

    def test_no_concurrency_group_is_shared_without_a_reason(self):
        shared = set()
        for name, workflow in self.workflows.items():
            for group, _ in _settings(workflow):
                self.assertTrue(group, f"{name}: a concurrency setting without a group")
                if group == _standard_group(name):
                    continue
                key = (name, "*") if (name, "*") in SHARED_GROUPS else (name, group)
                if not _unique_per_run(group) or key in SHARED_GROUPS:
                    shared.add(key)
        self.assertEqual(shared, set(SHARED_GROUPS))

    def test_parser_reads_block_inline_and_job_level_settings(self):
        workflow = ("concurrency:\n  # Why.\n  group: a-${{ github.run_id }}\n\n"
                    "  cancel-in-progress: 'false'  # trailing\n"
                    "jobs:\n  deploy:\n    concurrency:\n      group: pages\n"
                    "      cancel-in-progress: ${{ x }}\n    steps:\n"
                    "      - run: |\n          concurrency: not-a-setting\n"
                    "  other:\n    concurrency: 'inline-group'  # note\n")
        self.assertEqual(list(_settings(workflow)), [
            ("a-${{ github.run_id }}", "false"),
            ("pages", "${{ x }}"),
            ("inline-group", None),
        ])
        with self.assertRaises(ValueError):
            list(_settings("concurrency: {group: g, cancel-in-progress: true}\n"))

    def test_trigger_parser_reads_default_and_explicit_types(self):
        self.assertEqual(_pull_request_types(_triggers("on:\n  pull_request:\n  push:\n")),
                         list(HEAD_COMMIT_ACTIONS))
        self.assertEqual(_pull_request_types(_triggers(
            "on:\n  pull_request:\n    paths:\n      - a\n\n    types: [edited, labeled]\n"
            "jobs:\n  x:\n    types: [opened]\n")), ["edited", "labeled"])
        self.assertEqual(_pull_request_types(_triggers(
            "on:\n  pull_request:\n  # Why.\n    types: [opened, labeled]  # note\n")),
            ["opened", "labeled"])
        self.assertIsNone(_pull_request_types(_triggers("on:\n  push:\njobs:\n")))
        with self.assertRaises(ValueError):
            _pull_request_types(_triggers("on:\n  pull_request:\n    types:\n      - labeled\n"))
        self.assertEqual(_pull_request_types(_triggers(
            "on:\n  pull_request:\n  \n    types: [labeled]\n")), ["labeled"])
        self.assertRegex(_triggers("name: x\non:\n  push:\n# Note.\n  release:\njobs:\n"),
                         r"(?m)^  release:")

    def test_a_conditional_group_is_not_unique_per_run(self):
        self.assertTrue(_unique_per_run("run-${{ github.workflow }}-${{ github.run_id }}"))
        self.assertFalse(_unique_per_run(HEAD_COMMIT_GROUP))
        self.assertFalse(_unique_per_run("pages-publish"))

if __name__ == "__main__":
    unittest.main()
