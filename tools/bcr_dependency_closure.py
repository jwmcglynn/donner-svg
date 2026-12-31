"""Check the configured downstream BCR dependency closure of Donner's consumer libraries.

The input is `bazel cquery --output=label_kind` over the libraries a downstream consumer builds.
`--configuration=default` checks the settings that a consumer gets without choosing any: the closure
must contain Geode, full text and scripts, and not tiny-skia. `--configuration=cpu` checks
tiny-skia with basic text: the closure must contain those, and no Geode, full-text or script
target.

Neither closure may contain a development-only, WebGPU or test target, a Rust rule or Rust source, or
a repository of a Rust rule set, toolchain or crate. It must also contain a cc_toolchain rule, which
a query without implicit dependencies lacks, and an exec tool of the C++ rules (`link_dynamic_library` or
`def_parser` from bazel_tools) in a configuration other than the libraries' own, which a query
without tool dependencies lacks. After the real closure passes, the check appends Rust edges to the
same query output and requires each to be rejected, which proves the parser and classifier still
recognize Rust.
"""

from __future__ import annotations

import argparse
import ast
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
import re


MAX_MODULE_BYTES = 1024 * 1024
MAX_LABEL_BYTES = 10 * 1024 * 1024
LABEL = re.compile(r"(?:@{1,2}[^/]+)?//[^\s]+\Z")
# One `cquery --output=label_kind` line: the target kind, the label, then its configuration.
KINDED_TARGET = re.compile(
    r"(?P<kind>[A-Za-z_][\w]*(?: [a-z]+)?) (?P<label>(?:@{1,2}[^/\s]+)?//\S+)"
    r"(?: \((?P<configuration>[^)]*)\))?\Z"
)
# Implicit tools the C++ rules build in the exec configuration for any C++ library. Following tool
# dependencies reaches them; --notool_deps and --noimplicit_deps drop them.
CPP_EXEC_TOOLS = frozenset({
    "//tools/cpp:link_dynamic_library",
    "//tools/def_parser:def_parser",
})
# Bazel prints the canonical name of the module, or the name that the root module gave it.
DONNER_REPOSITORIES = frozenset({"donner-svg", "donner"})
LIBRARY_ANCHOR = "//donner/base:base"
RUST_SOURCE = re.compile(r"(?:\.rs|[:/](?:Cargo\.toml|Cargo\.lock))\Z", re.IGNORECASE)
RUST_NAME = re.compile(r"(?:^|[+~_./:-])(?:rust|cargo|crate)")
RUST_RULE = re.compile(r"(?:^|_)(?:rust|cargo|crate)")
# Every configuration contains these.
COMMON_TARGETS = frozenset({
    "//donner/base:base",
    "//donner/css:css",
    "//donner/svg:svg",
    "//donner/svg/renderer:renderer",
    "//donner/svg/text:bidi_paragraph",
    "//donner/svg/text:BidiParagraph.cc",
    # Full text also measures with this backend.
    "//donner/svg/text:text_backend_simple",
    "//donner/svg/text:TextBackendSimple.cc",
})
CPU_TARGETS = frozenset({
    "//donner/svg/renderer:renderer_tiny_skia",
    "//donner/svg/renderer:RendererTinySkiaBackend.cc",
})
FULL_TARGETS = frozenset({
    "//donner/script:script_engine",
    "//donner/script:ScriptEngine.cc",
    "//donner/svg/renderer:renderer_geode",
    "//donner/svg/renderer:RendererGeodeBackend.cc",
    "//donner/svg/renderer:RendererGeode.cc",
    "//donner/svg/text:text_backend_full",
    "//donner/svg/text:TextBackendFull.cc",
})
# The library that each repository of a renderer or feature provides. These repositories are not
# development-only, because every module that depends on Donner can select them.
CPU_LIBRARIES = {"tiny-skia-cpp": "//src:tiny_skia_lib"}
FULL_LIBRARIES = {
    "brotli": "//:brotlidec",
    "freetype": "//:freetype",
    "harfbuzz": "//:harfbuzz",
    "quickjs-ng": "//:quickjs",
    "woff2": "//:woff2_decode",
}


@dataclass(frozen=True)
class Configuration:
    """What the closure of one configuration must and must not contain."""

    summary: str
    required_targets: frozenset[str]
    forbidden_targets: frozenset[str]
    forbidden_packages: tuple[str, ...]
    required_libraries: Mapping[str, str]
    forbidden_repositories: frozenset[str]


CONFIGURATIONS = {
    "default": Configuration(
        summary="Geode, full text and scripts; no dev, tiny-skia, WebGPU or test targets",
        required_targets=COMMON_TARGETS | FULL_TARGETS,
        forbidden_targets=CPU_TARGETS,
        forbidden_packages=("//third_party/webgpu-cpp",),
        required_libraries=FULL_LIBRARIES,
        forbidden_repositories=frozenset(CPU_LIBRARIES),
    ),
    "cpu": Configuration(
        summary="tiny-skia and base text; no dev, Geode, WebGPU or test targets",
        required_targets=COMMON_TARGETS | CPU_TARGETS,
        forbidden_targets=FULL_TARGETS,
        forbidden_packages=("//donner/gpu", "//donner/svg/renderer/geode",
                            "//third_party/webgpu-cpp"),
        required_libraries=CPU_LIBRARIES,
        forbidden_repositories=frozenset(FULL_LIBRARIES),
    ),
}
# `cquery --output=label_kind` lines the check must reject once appended to a passing closure: an
# in-tree Rust rule and Rust sources, and the rule set, toolchain and crate repositories under Bazel
# 8 (`+`) and Bazel 7 (`~`) names.
INJECTED_RUST_EDGES = (
    "rust_library rule @@donner-svg+//donner/svg:injected_edge (0123abc)",
    "source file @@donner-svg+//donner/svg:injected_edge.rs (null)",
    "source file @@donner-svg+//donner/svg:Cargo.toml (null)",
    "toolchain rule @@rules_rust+//rust/private:injected_edge (0123abc)",
    "toolchain rule @@rules_rust~//rust/private:injected_edge (0123abc)",
    "alias rule @@rules_rust++rust+rust_toolchains//:injected_edge (0123abc)",
    "alias rule @@rules_rust~~rust~rust_toolchains//:injected_edge (0123abc)",
    "filegroup rule @@rules_rust++crate+crates__injected-1.0.0//:injected_edge (0123abc)",
    "filegroup rule @@rules_rust~~crate~crates__injected-1.0.0//:injected_edge (0123abc)",
)


@dataclass(frozen=True)
class ConfiguredTarget:
    """One row of `cquery --output=label_kind`: `configuration` is "null" for files."""

    kind: str
    label: str
    configuration: str


def keyword(call: ast.Call, name: str) -> object | None:
    for item in call.keywords:
        if item.arg == name:
            return ast.literal_eval(item.value)
    return None


def assigned_calls(tree: ast.Module, function: str) -> dict[str, ast.Call]:
    """Each `variable = function(...)` at the top level of MODULE.bazel."""
    return {target.id: statement.value for statement in tree.body
            if isinstance(statement, ast.Assign) and isinstance(statement.value, ast.Call)
            and isinstance(statement.value.func, ast.Name) and statement.value.func.id == function
            for target in statement.targets if isinstance(target, ast.Name)}


def dev_extensions(tree: ast.Module) -> set[str]:
    return {name for name, call in assigned_calls(tree, "use_extension").items()
            if keyword(call, "dev_dependency") is True}


def direct_dev_names(node: ast.AST) -> set[str]:
    if not isinstance(node, ast.Call) or not isinstance(node.func, ast.Name):
        return set()
    if node.func.id not in {"bazel_dep", "http_file", "new_local_repository", "local_repository"}:
        return set()
    if keyword(node, "dev_dependency") is not True:
        return set()
    return {value for field in ("name", "repo_name")
            if isinstance((value := keyword(node, field)), str)}


def declared_dev_repositories(tree: ast.Module) -> set[str]:
    names: set[str] = set()
    for node in ast.walk(tree):
        names.update(direct_dev_names(node))
    return names


def use_repo_names(call: ast.Call, extensions: set[str]) -> set[str]:
    if not isinstance(call.func, ast.Name) or call.func.id != "use_repo":
        return set()
    if not call.args or not isinstance(call.args[0], ast.Name):
        return set()
    if call.args[0].id not in extensions:
        return set()
    names = {ast.literal_eval(arg) for arg in call.args[1:]}
    names.update(item.arg for item in call.keywords if item.arg)
    names.update(ast.literal_eval(item.value) for item in call.keywords)
    return names


def extension_rule_name(call: ast.Call, extensions: set[str]) -> set[str]:
    if not isinstance(call.func, ast.Attribute) or not isinstance(call.func.value, ast.Name):
        return set()
    if call.func.value.id not in extensions:
        return set()
    value = keyword(call, "name")
    return {value} if isinstance(value, str) else set()


def extension_dev_repositories(tree: ast.Module, extensions: set[str]) -> set[str]:
    names: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            names.update(use_repo_names(node, extensions))
            names.update(extension_rule_name(node, extensions))
    return names


def dev_repository_names(module_text: str) -> set[str]:
    tree = ast.parse(module_text)
    names = declared_dev_repositories(tree)
    names.update(extension_dev_repositories(tree, dev_extensions(tree)))
    if not names:
        raise ValueError("MODULE.bazel declared no development-only repositories")
    return names


def consumer_repository_names(module_text: str) -> set[str]:
    """Names of the modules and repositories declared without `dev_dependency = True`.

    A project that depends on Donner gets all of these in its own dependency graph.
    """
    tree = ast.parse(module_text)
    rules = {"bazel_dep", *assigned_calls(tree, "use_repo_rule")}
    extensions = assigned_calls(tree, "use_extension").keys() - dev_extensions(tree)
    names: set[str] = set()
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        names.update(use_repo_names(node, extensions))
        if (isinstance(node.func, ast.Name) and node.func.id in rules
                and keyword(node, "dev_dependency") is not True):
            names.add(str(keyword(node, "name")))
    return names


def configured_targets(contents: str) -> tuple[ConfiguredTarget, ...]:
    """Parse each row of a `cquery --output=label_kind` result, in order and without repeats."""
    targets: dict[ConfiguredTarget, None] = {}
    for raw in contents.splitlines():
        if not raw:
            continue
        match = KINDED_TARGET.fullmatch(raw)
        if not match or not LABEL.fullmatch(match.group("label")):
            raise ValueError("configured dependency query contains a line without a kind and label")
        target = ConfiguredTarget(match.group("kind"), match.group("label"),
                                  match.group("configuration") or "")
        targets[target] = None
    if not targets:
        raise ValueError("configured dependency query returned no labels")
    return tuple(targets)


def repository_parts(label: str) -> set[str]:
    if not label.startswith("@"):
        return set()
    repository = label.lstrip("@").split("//", 1)[0]
    return set(re.split(r"[+~]", repository)) - {""}


def local_target(label: str) -> str:
    return "//" + label.split("//", 1)[1]


def forbidden_target(target: str, configuration: Configuration) -> bool:
    return target in configuration.forbidden_targets or any(
        target.startswith(package + separator)
        for package in configuration.forbidden_packages for separator in (":", "/"))


def test_target(target: str) -> bool:
    package, _, name = target[2:].partition(":")
    return (any(part in {"tests", "testdata"} for part in package.split("/"))
            or name.endswith(("_test", "_tests")) or name.startswith("test_"))


def check_sheenbidi_runtime(labels: set[str]) -> None:
    """Require both the public runtime target and its compiled C source."""
    for target in ("//:sheenbidi", "//:Source/SheenBidi.c"):
        if not any("sheenbidi" in repository_parts(label) and local_target(label) == target
                   for label in labels):
            raise ValueError("closure is missing the SheenBidi runtime dependency")


def check_backend(labels: set[str], configuration: Configuration) -> None:
    donner_labels = {label for label in labels if DONNER_REPOSITORIES & repository_parts(label)}
    targets = {local_target(label) for label in donner_labels}
    missing = configuration.required_targets - targets
    if missing:
        raise ValueError(f"closure is missing {', '.join(sorted(missing))}")
    check_sheenbidi_runtime(labels)
    forbidden = sorted(target for target in targets
                       if forbidden_target(target, configuration) or test_target(target))
    if forbidden:
        raise ValueError(f"closure includes {', '.join(forbidden[:5])}, "
                         "which this configuration must not reach")
    if any(RUST_NAME.search(target) for target in targets):
        raise ValueError("closure includes an in-tree Rust target")


def check_coverage(targets: tuple[ConfiguredTarget, ...]) -> None:
    """Reject a closure queried without the implicit and tool dependencies that build it.

    Without implicit dependencies no cc_toolchain rule appears. Without tool dependencies none of
    the C++ rules' exec tools (`@bazel_tools//tools/cpp:link_dynamic_library`,
    `@bazel_tools//tools/def_parser:def_parser`) appears in a configuration other than the one the
    libraries are built in.
    """
    if not any(target.kind == "cc_toolchain rule" for target in targets):
        raise ValueError("closure has no cc_toolchain rule; query it with implicit dependencies")
    library_configurations = {
        target.configuration for target in targets
        if local_target(target.label) == LIBRARY_ANCHOR
        and DONNER_REPOSITORIES & repository_parts(target.label)
    }
    if not any(
        "bazel_tools" in repository_parts(target.label)
        and local_target(target.label) in CPP_EXEC_TOOLS
        and target.configuration not in ("", "null")
        and target.configuration not in library_configurations
        for target in targets
    ):
        raise ValueError("closure has no C++ exec tool (link_dynamic_library or def_parser) "
                         "outside the libraries' configuration; query it with tool dependencies")


def check_rules(targets: tuple[ConfiguredTarget, ...]) -> None:
    for target in targets:
        if target.kind.endswith(" rule") and RUST_RULE.search(target.kind.removesuffix(" rule")):
            raise ValueError("closure includes a Rust rule")
        if target.kind == "source file" and RUST_SOURCE.search(target.label):
            raise ValueError("closure includes a Rust source file")


def check_feature_repositories(labels: set[str], configuration: Configuration) -> None:
    repositories = {part for label in labels for part in repository_parts(label)}
    forbidden = sorted(repositories & configuration.forbidden_repositories)
    if forbidden:
        raise ValueError(f"closure includes repositories of other features: {', '.join(forbidden)}")
    for repository, library in configuration.required_libraries.items():
        if not any(repository in repository_parts(label) and local_target(label) == library
                   for label in labels):
            raise ValueError(f"closure is missing the library of {repository}")


def check_external_repositories(labels: set[str], dev_repositories: set[str],
                                configuration: Configuration) -> None:
    # Rust is reported first, so a Rust repository that is also development-only names Rust.
    if any(
        RUST_NAME.search(part) or "webgpu" in part or "wgpu" in part
        for label in labels for part in repository_parts(label)
    ):
        raise ValueError("closure includes Rust or WebGPU repositories")
    check_feature_repositories(labels, configuration)
    if any(repository_parts(label) & dev_repositories for label in labels):
        raise ValueError("closure includes development-only repositories")


def check_closure(targets: tuple[ConfiguredTarget, ...], dev_repositories: set[str],
                  configuration: Configuration) -> None:
    labels = {target.label for target in targets}
    check_backend(labels, configuration)
    check_coverage(targets)
    check_rules(targets)
    check_external_repositories(labels, dev_repositories, configuration)


def check_injected_rust_edges(contents: str, dev_repositories: set[str],
                              configuration: Configuration) -> int:
    """Append each Rust edge to the passing query output and require it to be rejected.

    Returns the number of rejected edges, which equals the number injected.
    """
    rejected = 0
    for line in INJECTED_RUST_EDGES:
        try:
            check_closure(configured_targets(contents.rstrip("\n") + "\n" + line + "\n"),
                          dev_repositories, configuration)
        except ValueError as error:
            if "Rust" not in str(error):
                raise ValueError(f"injected `{line}` failed for another reason: {error}")
            rejected += 1
            continue
        raise ValueError(f"the check accepted an injected Rust edge: `{line}`")
    return rejected


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--module", required=True, type=Path)
    parser.add_argument("--labels", required=True, type=Path)
    parser.add_argument("--configuration", required=True, choices=sorted(CONFIGURATIONS))
    args = parser.parse_args()
    configuration = CONFIGURATIONS[args.configuration]
    too_large = (args.module.stat().st_size > MAX_MODULE_BYTES
                 or args.labels.stat().st_size > MAX_LABEL_BYTES)
    if too_large:
        raise ValueError("module or configured closure exceeds its size limit")
    names = dev_repository_names(args.module.read_text(encoding="utf-8"))
    contents = args.labels.read_text(encoding="utf-8")
    targets = configured_targets(contents)
    check_closure(targets, names, configuration)
    rejected = check_injected_rust_edges(contents, names, configuration)
    configurations = len({target.configuration for target in targets
                          if target.configuration not in ("", "null")})
    print(f"BCR consumer closure: {len(targets)} configured targets in {configurations} "
          f"configurations; {configuration.summary}; "
          f"no Rust rule, source, toolchain or crate; {rejected} of {len(INJECTED_RUST_EDGES)} "
          "injected Rust edges rejected")


if __name__ == "__main__":
    try:
        main()
    except (OSError, SyntaxError, ValueError) as error:
        raise SystemExit(f"BCR consumer dependency check failed: {error}") from None
