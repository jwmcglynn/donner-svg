"""Tests for the options that a module sets with donner.configure() and donner.tiny()."""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(":extensions.bzl", "TINY_DEFAULTS", "resolve_config")

def _module(configure = [], tiny = [], is_root = True):
    return struct(is_root = is_root, tags = struct(configure = configure, tiny = tiny))

def _tag(**overrides):
    return struct(**(resolve_config([]).config | overrides))

def _no_tag_test_impl(ctx):
    env = unittest.begin(ctx)
    for modules in ([], [_module()]):
        config = resolve_config(modules).config
        asserts.equals(env, "geode", config["renderer"])
        for feature in ("filters", "scripting", "text", "text_full", "threading", "webp"):
            asserts.true(env, config[feature], feature)
    return unittest.end(env)

def _tiny_defaults_test_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, "tiny_skia", TINY_DEFAULTS["renderer"])
    asserts.true(env, TINY_DEFAULTS["text"])
    asserts.false(env, TINY_DEFAULTS["text_full"])
    asserts.false(env, TINY_DEFAULTS["filters"])
    asserts.false(env, TINY_DEFAULTS["scripting"])
    asserts.equals(env, resolve_config([]).config.keys(), TINY_DEFAULTS.keys())
    return unittest.end(env)

def _last_tag_applies_test_impl(ctx):
    env = unittest.begin(ctx)
    tag = _tag(filters = False, webp = False)
    for module in (_module(configure = [_tag(), tag]), _module(tiny = [_tag(), tag])):
        result = resolve_config([module])
        asserts.equals(env, None, result.error)
        asserts.false(env, result.config["filters"])
        asserts.false(env, result.config["webp"])
        asserts.true(env, result.config["text"])
        asserts.equals(env, TINY_DEFAULTS.keys(), result.config.keys())
    return unittest.end(env)

def _only_the_root_module_applies_test_impl(ctx):
    env = unittest.begin(ctx)
    dependency = _module(configure = [_tag(text = False)], tiny = [_tag()], is_root = False)
    root = _module(tiny = [_tag(filters = False)])
    for modules in ([root, dependency], [dependency, root]):
        result = resolve_config(modules)
        asserts.equals(env, None, result.error)
        asserts.false(env, result.config["filters"])
        asserts.true(env, result.config["text"])
    asserts.equals(env, resolve_config([]), resolve_config([dependency]))
    return unittest.end(env)

def _invalid_options_test_impl(ctx):
    env = unittest.begin(ctx)
    both = resolve_config([_module(configure = [_tag()], tiny = [_tag()])])
    asserts.true(env, "not both" in both.error)
    geode = _tag(renderer = "geode", threading = False)
    for module in (_module(configure = [geode]), _module(tiny = [geode])):
        asserts.true(env, "requires threading" in resolve_config([module]).error)
    return unittest.end(env)

_no_tag_test = unittest.make(_no_tag_test_impl)
_tiny_defaults_test = unittest.make(_tiny_defaults_test_impl)
_last_tag_applies_test = unittest.make(_last_tag_applies_test_impl)
_only_the_root_module_applies_test = unittest.make(_only_the_root_module_applies_test_impl)
_invalid_options_test = unittest.make(_invalid_options_test_impl)

def extensions_test_suite(name):
    unittest.suite(
        name,
        _no_tag_test,
        _tiny_defaults_test,
        _last_tag_applies_test,
        _only_the_root_module_applies_test,
        _invalid_options_test,
    )
