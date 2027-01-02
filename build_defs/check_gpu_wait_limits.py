#!/usr/bin/env python3
"""Checks that GPU-opening tests receive the test wait limit through build macros.

Every `opens_gpu_device = True` test gets `//donner/svg/renderer/geode:test_gpu_wait_limit` from
its build macro rather than by hand in BUILD files, except tests in `//donner/gpu/...` (which do
not use `GeodeDevice`) and tests that explicitly opt into product wait limits with a written
reason. This check enforces four invariants over `.bzl` and BUILD files:

  1. A macro taking `opens_gpu_device` adds the limit (after `variant_neutral_test_lib`, if used)
     or forwards `opens_gpu_device` to the underlying test rule or macro.
  2. A `donner_multi_transitioned_test` or `donner_variant_cc_test` with `opens_gpu_device = True`
     wraps a `dep` whose own target also sets `opens_gpu_device = True`.
  3. Any target that sets `product_gpu_wait_limits` gives a non-empty reason string and sets
     `opens_gpu_device = True`.
  4. No BUILD file names `test_gpu_wait_limit` by hand outside its own library definition.

Usage: python3 build_defs/check_gpu_wait_limits.py [file...]
With no arguments it checks every tracked `.bzl`, `BUILD`, and `BUILD.bazel` file outside
`third_party/`; run it from the repository root.
"""

import ast
import subprocess
import sys

WAIT_LIMIT_NAME = "test_gpu_wait_limit"
WAIT_LIMIT_LABEL = "//donner/svg/renderer/geode:" + WAIT_LIMIT_NAME
WAIT_LIMIT_BUILD = "donner/svg/renderer/geode/BUILD.bazel"

# Loading-only transition fixtures that wrap a cross-package dummy target and never execute.
REVIEWED_WRAPPER_FIXTURES = {
    "//build_defs:gpu_registration_fixture":
        "loading-only incompatible fixture wrapping //tools/ci:ci_linux_kernel_test",
}

_DELEGATE_TEST_MACROS = ("donner_cc_test", "editor_cc_test")
_WRAPPER_MACROS = (
    "_donner_multi_transitioned_test",
    "donner_multi_transitioned_test",
    "donner_variant_cc_test",
)


def is_build_file(path):
    return path.rsplit("/", 1)[-1] in ("BUILD", "BUILD.bazel")


def is_bzl_file(path):
    return path.endswith(".bzl")


def is_checked_path(path):
    if path.startswith("third_party/"):
        return False
    return is_build_file(path) or is_bzl_file(path)


def _package_of(path):
    return path.rsplit("/", 1)[0] if "/" in path else ""


def _label_of(path, target_name):
    pkg = _package_of(path)
    return "//%s:%s" % (pkg, target_name) if pkg else "//:%s" % target_name


def _keyword(call, name):
    for kw in call.keywords:
        if kw.arg == name:
            return kw.value
    return None


def _call_name(call):
    if isinstance(call.func, ast.Name):
        return call.func.id
    if isinstance(call.func, ast.Attribute):
        return call.func.attr
    return None


def _const_str(node):
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    return None


def _const_bool(node):
    if isinstance(node, ast.Constant) and isinstance(node.value, bool):
        return node.value
    return None


def _load_aliases(tree):
    aliases = {}
    for stmt in tree.body:
        if not (isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Call)):
            continue
        if _call_name(stmt.value) != "load":
            continue
        for kw in stmt.value.keywords:
            target = _const_str(kw.value)
            if kw.arg and target is not None:
                aliases[kw.arg] = target
    return aliases


def _bzl_param_names(func):
    args = func.args
    return {arg.arg for arg in args.posonlyargs + args.args + args.kwonlyargs}


def _find_calls(node, names):
    return [
        child
        for child in ast.walk(node)
        if isinstance(child, ast.Call) and _call_name(child) in names
    ]


def _wait_limit_lines(node):
    """Returns the lines with the label itself. Text that only mentions it, such as a docstring, does
    not add the limit."""
    return [
        child.lineno
        for child in ast.walk(node)
        if isinstance(child, ast.Constant)
        and child.value == WAIT_LIMIT_LABEL
    ]


def _check_cc_test_macro(path, func, params):
    macro_label = "%s:%s" % (_label_of(path, path.rsplit("/", 1)[-1]), func.name)
    limit_lines = _wait_limit_lines(func)
    if not limit_lines:
        return ["%s:%d: %s takes opens_gpu_device but does not add %s"
                % (path, func.lineno, macro_label, WAIT_LIMIT_LABEL)]
    problems = []
    neutral_calls = _find_calls(func, ("variant_neutral_test_lib",))
    if neutral_calls and min(limit_lines) <= max(call.lineno for call in neutral_calls):
        problems.append("%s:%d: %s adds %s before variant_neutral_test_lib"
                        % (path, min(limit_lines), macro_label, WAIT_LIMIT_LABEL))
    if "product_gpu_wait_limits" not in params:
        problems.append("%s:%d: %s takes opens_gpu_device without product_gpu_wait_limits"
                        % (path, func.lineno, macro_label))
    return problems


def _check_delegate_macro(path, func, calls, kind_label):
    macro_label = "%s:%s" % (_label_of(path, path.rsplit("/", 1)[-1]), func.name)
    problems = []
    for call in calls:
        if _keyword(call, "opens_gpu_device") is None:
            problems.append("%s:%d: %s takes opens_gpu_device but does not forward it to %s"
                            % (path, call.lineno, macro_label, kind_label))
    return problems


def _check_paired_bzl_macro(path, func):
    """Checks macros (like vulkan_driver_test) that wrap their own donner_cc_test with
    opens_gpu_device = True."""
    wrappers = [
        call for call in _find_calls(func, ("donner_multi_transitioned_test",))
        if _const_bool(_keyword(call, "opens_gpu_device")) is True
    ]
    if not wrappers:
        return []
    inner_tests = _find_calls(func, _DELEGATE_TEST_MACROS)
    if not inner_tests:
        return []
    macro_label = "%s:%s" % (_label_of(path, path.rsplit("/", 1)[-1]), func.name)
    problems = []
    for call in inner_tests:
        if _const_bool(_keyword(call, "opens_gpu_device")) is not True:
            problems.append(
                "%s:%d: %s wraps %s with opens_gpu_device = True without setting "
                "opens_gpu_device = True on its inner test target"
                % (path, call.lineno, macro_label, _call_name(call))
            )
    return problems


def _check_gpu_macro(path, func, params):
    if _find_calls(func, ("cc_test",)):
        return _check_cc_test_macro(path, func, params)
    delegate_calls = _find_calls(func, _DELEGATE_TEST_MACROS)
    if delegate_calls:
        if _wait_limit_lines(func):
            return []
        return _check_delegate_macro(path, func, delegate_calls, "its underlying test")
    wrapper_calls = _find_calls(func, _WRAPPER_MACROS)
    if "dep" in params and wrapper_calls:
        return _check_delegate_macro(path, func, wrapper_calls, "its transition wrapper")
    if _wait_limit_lines(func):
        return []
    macro_label = "%s:%s" % (_label_of(path, path.rsplit("/", 1)[-1]), func.name)
    return ["%s:%d: %s takes opens_gpu_device but does not add %s"
            % (path, func.lineno, macro_label, WAIT_LIMIT_LABEL)]


def _bzl_problems(path, tree):
    problems = []
    for node in tree.body:
        if not isinstance(node, ast.FunctionDef):
            continue
        params = _bzl_param_names(node)
        if "opens_gpu_device" not in params:
            problems.extend(_check_paired_bzl_macro(path, node))
        else:
            problems.extend(_check_gpu_macro(path, node, params))
    return problems


def _comprehension_names(comp):
    """Extracts string target names bound by simple list comprehensions."""
    if len(comp.generators) != 1:
        return []
    gen = comp.generators[0]
    if not isinstance(gen.iter, (ast.List, ast.Tuple)):
        return []
    target = gen.target
    if isinstance(target, ast.Name):
        return [(target.id, val) for elem in gen.iter.elts
                for val in [_const_str(elem)] if val is not None]
    if isinstance(target, ast.Tuple) and target.elts and isinstance(target.elts[0], ast.Name):
        var = target.elts[0].id
        return [(var, _const_str(elem.elts[0])) for elem in gen.iter.elts
                if isinstance(elem, (ast.Tuple, ast.List)) and elem.elts
                and _const_str(elem.elts[0]) is not None]
    return []


def _index_comp_targets(comp, aliases, targets):
    if not isinstance(comp.elt, ast.Call):
        return
    name_expr = _keyword(comp.elt, "name")
    if not isinstance(name_expr, ast.Name):
        return
    kind = aliases.get(_call_name(comp.elt), _call_name(comp.elt))
    ogd = _const_bool(_keyword(comp.elt, "opens_gpu_device")) is True
    for var, val in _comprehension_names(comp):
        if var == name_expr.id:
            targets[val] = (kind, ogd, comp.elt)


def _index_call_target(call, aliases, targets):
    name = _const_str(_keyword(call, "name"))
    if name is None:
        return
    kind = aliases.get(_call_name(call), _call_name(call))
    ogd = _const_bool(_keyword(call, "opens_gpu_device")) is True
    targets[name] = (kind, ogd, call)


def _index_build_targets(tree, aliases):
    targets = {}
    for node in ast.walk(tree):
        if isinstance(node, ast.ListComp):
            _index_comp_targets(node, aliases, targets)
        elif isinstance(node, ast.Call):
            _index_call_target(node, aliases, targets)
    return targets


def _call_label(path, call):
    name_node = _keyword(call, "name")
    name = _const_str(name_node)
    if name is not None:
        return _label_of(path, name)
    dep = _const_str(_keyword(call, "dep"))
    if dep:
        return "%s(dep=%s)" % (_label_of(path, "<dynamic>"), dep)
    return _label_of(path, "<unnamed>")


def _wrapper_dep_problems(path, tree, aliases, targets):
    problems = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        kind = aliases.get(_call_name(node), _call_name(node))
        if kind not in ("donner_multi_transitioned_test", "donner_variant_cc_test"):
            continue
        if _const_bool(_keyword(node, "opens_gpu_device")) is not True:
            continue
        label = _call_label(path, node)
        if label in REVIEWED_WRAPPER_FIXTURES:
            continue
        dep = _const_str(_keyword(node, "dep"))
        if not dep or not dep.startswith(":"):
            problems.append("%s:%d: %s sets opens_gpu_device = True on non-local dep %r"
                            % (path, node.lineno, label, dep))
            continue
        dep_name = dep[1:]
        dep_info = targets.get(dep_name)
        if dep_info is None or not dep_info[1]:
            problems.append(
                "%s:%d: %s sets opens_gpu_device = True, but its dep %s does not have "
                "opens_gpu_device = True"
                % (path, node.lineno, label, _label_of(path, dep_name))
            )
    return problems


def _product_limit_problems(path, tree):
    problems = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        val = _keyword(node, "product_gpu_wait_limits")
        if val is None:
            continue
        if isinstance(val, ast.Constant) and val.value is None:
            continue
        label = _call_label(path, node)
        reason = _const_str(val)
        if reason is None or not reason.strip():
            problems.append(
                "%s:%d: %s keeps product GPU wait limits without a non-empty written reason"
                % (path, node.lineno, label)
            )
        elif _const_bool(_keyword(node, "opens_gpu_device")) is not True:
            problems.append(
                "%s:%d: %s sets product_gpu_wait_limits without opens_gpu_device = True"
                % (path, node.lineno, label)
            )
    return problems


def _exempt_limit_definition_ids(path, tree):
    if path != WAIT_LIMIT_BUILD:
        return set()
    exempt = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Call) and _call_name(node) == "donner_cc_library":
            name_node = _keyword(node, "name")
            if _const_str(name_node) == WAIT_LIMIT_NAME:
                exempt.add(id(name_node))
    return exempt


def _owner_label_for_stmt(path, stmt):
    if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name):
        return _label_of(path, stmt.targets[0].id)
    for node in ast.walk(stmt):
        if isinstance(node, ast.Call) and _keyword(node, "name") is not None:
            return _call_label(path, node)
    return _label_of(path, "<top-level>")


def _manual_limit_problems(path, tree):
    exempt = _exempt_limit_definition_ids(path, tree)
    exempt.update(
        id(_keyword(node, "product_gpu_wait_limits"))
        for node in ast.walk(tree)
        if isinstance(node, ast.Call)
    )
    problems = []
    for stmt in tree.body:
        owner = _owner_label_for_stmt(path, stmt)
        for node in ast.walk(stmt):
            text = _const_str(node)
            if text is None or id(node) in exempt:
                continue
            if WAIT_LIMIT_NAME in text:
                problems.append(
                    "%s:%d: %s names %s by hand; set opens_gpu_device = True instead"
                    % (path, node.lineno, owner, WAIT_LIMIT_NAME)
                )
    return problems


def _build_problems(path, tree):
    aliases = _load_aliases(tree)
    targets = _index_build_targets(tree, aliases)
    return (
        _wrapper_dep_problems(path, tree, aliases, targets)
        + _product_limit_problems(path, tree)
        + _manual_limit_problems(path, tree)
    )


def problems(files):
    """Checks Starlark `.bzl` and BUILD file texts, keyed by repository path."""
    found = []
    for path, text in sorted(files.items()):
        if not is_checked_path(path):
            continue
        try:
            tree = ast.parse(text, filename=path)
        except SyntaxError as error:
            found.append("%s:%s: cannot be parsed, so GPU wait limits cannot be checked"
                         % (path, error.lineno))
            continue
        if is_bzl_file(path):
            found.extend(_bzl_problems(path, tree))
        elif is_build_file(path):
            found.extend(_build_problems(path, tree))
    return found


def _tracked_paths():
    listing = subprocess.run(["git", "ls-files", "-z"], check=True, capture_output=True).stdout
    return [path for path in listing.decode("utf-8").split("\0") if path and is_checked_path(path)]


def main(argv):
    files = {}
    for path in argv[1:] or _tracked_paths():
        with open(path, encoding="utf-8") as handle:
            files[path] = handle.read()
    found = problems(files)
    for problem in found:
        print(problem)
    print("Checked %d files for GPU wait limits: %d problem(s)." % (len(files), len(found)))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
