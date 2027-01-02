"""Full-text editor products and tests, independent of the core SVG feature tier."""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("@bazel_skylib//rules:common_settings.bzl", "BuildSettingInfo")
load("//build_defs:rules.bzl", "donner_cc_binary", "donner_cc_fuzzer", "donner_cc_test", "donner_multi_transitioned_binary", "donner_multi_transitioned_test")

EDITOR_RENDERER_BACKEND = "geode"
EDITOR_SCRIPTING = "true"
EDITOR_TEXT = "true"
EDITOR_TEXT_FULL = "true"

_FULL_TEXT_GUARD = "//donner/editor:requires_text_true_and_text_full_true"

_VARIANT_BACKENDS = {"geode": "geode", "text_full": "geode"}

_TEST_FORWARDED_ATTRS = ["size", "timeout", "shard_count", "flaky", "local", "target_compatible_with", "visibility"]

def editor_full_text_compatible_with():
    """Reject direct implementation use outside the editor's full-text configuration."""
    return select({
        "//donner/svg/renderer:text_full_enabled": [],
        "//conditions:default": ["@platforms//:incompatible"],
    })

def _editor_full_text_guard_impl(ctx):
    if not ctx.attr._text[BuildSettingInfo].value or not ctx.attr._text_full[BuildSettingInfo].value:
        fail("Editor implementation requires --//donner/svg/renderer:text=true and --//donner/svg/renderer:text_full=true; use the public editor entrypoint to select these automatically")
    return [CcInfo()]

editor_full_text_guard = rule(
    implementation = _editor_full_text_guard_impl,
    attrs = {
        "_text": attr.label(default = "//donner/svg/renderer:text"),
        "_text_full": attr.label(default = "//donner/svg/renderer:text_full"),
    },
)

def editor_cc_binary(name, deps = [], tags = [], renderer_backend = EDITOR_RENDERER_BACKEND, **kwargs):
    """Create an editor executable that always enables full text and scripting, and Geode by default."""
    implementation_kwargs = dict(kwargs)
    implementation_kwargs["visibility"] = ["//visibility:private"]
    donner_cc_binary(
        name = name + "_impl",
        deps = deps + [_FULL_TEXT_GUARD],
        tags = tags + ["manual"],
        **implementation_kwargs
    )
    donner_multi_transitioned_binary(
        name = name,
        dep = ":" + name + "_impl",
        renderer_backend = renderer_backend,
        full_text_only = True,
        scripting = EDITOR_SCRIPTING,
        text = EDITOR_TEXT,
        text_full = EDITOR_TEXT_FULL,
        tags = tags,
        **{key: kwargs[key] for key in ["target_compatible_with", "visibility", "testonly"] if key in kwargs}
    )

def editor_test_variants_error(name, renderer_backend, variants):
    """Check the variants of an editor test. Its targets differ only in the renderer backend.

    Args:
      name: Name of the test.
      renderer_backend: Renderer backend of the target without a variant.
      variants: Names of the variants.

    Returns:
      Why `editor_cc_test` refuses the variants, or None if it accepts them.
    """
    target_by_backend = {renderer_backend: name}
    for variant in variants:
        if variant not in _VARIANT_BACKENDS:
            return "Editor tests require full text; unsupported variant '{}'".format(variant)
        backend = _VARIANT_BACKENDS[variant]
        if backend in target_by_backend:
            return ("Editor test '{name}': variant '{variant}' runs the same tests in the same " +
                    "configuration as '{other}' (renderer_backend = \"{backend}\"). Remove the variant, " +
                    "or give the test another renderer_backend").format(
                backend = backend,
                name = name,
                other = target_by_backend[backend],
                variant = variant,
            )
        target_by_backend[backend] = name + "_" + variant
    return None

def editor_cc_test(name, deps = [], tags = [], variants = None, renderer_backend = EDITOR_RENDERER_BACKEND, opens_gpu_device = False, remote_parallel_ci = False, **kwargs):
    """Keep each editor test and backend variant on the full-text product configuration and Geode by default."""
    variants = variants or []
    variants_error = editor_test_variants_error(name, renderer_backend, variants)
    if variants_error:
        fail(variants_error)
    implementation_kwargs = dict(kwargs)
    implementation_kwargs["visibility"] = ["//visibility:private"]
    # Editor tests outside //donner/editor still require the full text tier, so default to
    # "text_full" neutral compiles rather than the core "default" (text_full=False) configuration.
    implementation_kwargs.setdefault("variant_neutral", "text_full")
    donner_cc_test(
        name = name + "_impl",
        deps = deps + [_FULL_TEXT_GUARD],
        tags = tags + ["manual"],
        opens_gpu_device = opens_gpu_device,
        **implementation_kwargs
    )
    forwarded = {key: kwargs[key] for key in _TEST_FORWARDED_ATTRS if key in kwargs}
    donner_multi_transitioned_test(
        name = name,
        dep = ":" + name + "_impl",
        renderer_backend = renderer_backend,
        full_text_only = True,
        scripting = EDITOR_SCRIPTING,
        text = EDITOR_TEXT,
        text_full = EDITOR_TEXT_FULL,
        fixed_args = kwargs.get("args", []),
        argument_files = kwargs.get("data", []),
        opens_gpu_device = opens_gpu_device,
        remote_parallel_ci = remote_parallel_ci,
        tags = tags,
        **forwarded
    )
    for variant in variants:
        donner_multi_transitioned_test(
            name = name + "_" + variant,
            dep = ":" + name + "_impl",
            renderer_backend = _VARIANT_BACKENDS[variant],
            full_text_only = True,
            scripting = EDITOR_SCRIPTING,
            text = EDITOR_TEXT,
            text_full = EDITOR_TEXT_FULL,
            fixed_args = kwargs.get("args", []),
            argument_files = kwargs.get("data", []),
            opens_gpu_device = opens_gpu_device,
            remote_parallel_ci = remote_parallel_ci,
            tags = tags + ["variant_" + variant],
            **forwarded
        )

def editor_perf_cc_test(name, correctness_srcs, wallclock_srcs, srcs = [], tags = [], wallclock_tags = [], **kwargs):
    """Keep correctness and opt-in performance measurements on the editor configuration."""
    if not correctness_srcs or not wallclock_srcs:
        fail("Editor performance tests require correctness and wallclock sources")
    editor_cc_test(
        name = name + "_correctness",
        srcs = srcs + correctness_srcs,
        tags = [tag for tag in tags if tag not in ["manual", "perf"]],
        **kwargs
    )
    editor_cc_test(
        name = name + "_wallclock",
        srcs = srcs + wallclock_srcs,
        tags = depset(tags + wallclock_tags + ["manual", "perf"]).to_list(),
        **kwargs
    )

def editor_cc_fuzzer(name, deps = [], renderer_backend = "inherit", **kwargs):
    """Keep editor corpus replay and mutation coverage on the full-text configuration."""
    donner_cc_fuzzer(
        name = name,
        deps = deps + [_FULL_TEXT_GUARD],
        full_text_only = True,
        renderer_backend = renderer_backend,
        **kwargs
    )
