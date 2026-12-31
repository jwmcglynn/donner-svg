"""Donner module extension for build-time feature configuration.

Usage in a downstream project's MODULE.bazel:

    donner = use_extension("@donner//config:extensions.bzl", "donner")
    donner.configure(
        renderer = "tiny_skia",
        scripting = False,
    )
    use_repo(donner, "donner_config")

Without options, donner.configure() selects the full library: it draws on the
GPU, and has full text, filters and scripts. A module that does not use this
extension gets the same.

For a smaller library, use donner.tiny() instead. It has the same options with
other defaults: tiny-skia, simple text, no filters and no scripts. Set an option
to add a feature back:

    donner.tiny(filters = True)

Only the tags of the root module apply. A module uses one of the two tags.

Renderers:
  - renderer="geode":     GPU renderer (default): Metal on macOS, Vulkan on Linux, WebGPU in
                          WebAssembly builds. It draws nothing on a machine without a GPU or a
                          software driver. Also enables the Geode build targets, including
                          //donner/svg/renderer:geode_surface_renderer for presenting to an
                          application's Metal layer on macOS, or to a canvas in WebAssembly builds.
  - renderer="tiny_skia": Software rasterizer, for machines without a GPU.
  - renderer="skia":      Legacy value kept for compatibility; selects tiny_skia.

Filters:
  - filters=True:  Filter effects are drawn (default).
  - filters=False: The filter code is not linked, with either renderer. Elements are drawn without
                   their filters, and programs that use the filter element classes do not link.

Text rendering tiers:
  - text=False:              No text rendering, whatever text_full says.
  - text=True:               Simple text (stb_truetype only - TTF/OTF, kern-table kerning).
  - text=True, text_full=True: Full text (FreeType hinted outlines, HarfBuzz GSUB/GPOS, WOFF2)
                               (default).

Threading:
  - threading=True:  The task scheduler runs work on worker threads (default).
  - threading=False: Threading is compiled out: every task runs inline on its calling thread and
                     no thread is started. Same as --@donner//donner/base:threading=false.
                     Incompatible with renderer="geode" (Geode always builds with threads).

Scripts:
  - scripting=True:  Documents run their scripts when they are parsed, without access to files or the
                     network (default). An application can turn this off for each document with
                     SVGParser::Options::runScripts. WebAssembly builds never link the script
                     engine, so this has no effect there.
  - scripting=False: Scripts do not run, and the script engine is not linked. Same as
                     --@donner//donner/script:scripting=false.

Images:
  - webp=True:  WebP images decode, through libwebp (default).
  - webp=False: libwebp is not linked and a WebP image fails to load with a warning. Same as
                --@donner//donner/svg/resources:webp=false.
"""

# The full library. Donner's own MODULE.bazel selects other values for its builds and tests.
_DEFAULTS = dict(
    renderer = "geode",
    filters = True,
    scripting = True,
    text = True,
    text_full = True,
    threading = True,
    webp = True,
)

# The defaults of donner.tiny(), checked against `--config=tiny` by :tiny_settings_test. Every option
# is listed, so that a new default in _DEFAULTS never makes the small library larger.
TINY_DEFAULTS = dict(
    renderer = "tiny_skia",
    filters = False,
    scripting = False,
    text = True,
    text_full = False,
    threading = True,
    webp = True,
)

def _config_attrs(defaults):
    return {
        "renderer": attr.string(
            default = defaults["renderer"],
            values = ["geode", "skia", "tiny_skia"],
        ),
        "filters": attr.bool(default = defaults["filters"]),
        "scripting": attr.bool(default = defaults["scripting"]),
        "text": attr.bool(default = defaults["text"]),
        "text_full": attr.bool(default = defaults["text_full"]),
        "threading": attr.bool(default = defaults["threading"]),
        "webp": attr.bool(default = defaults["webp"]),
    }

_configure = tag_class(attrs = _config_attrs(_DEFAULTS))
_tiny = tag_class(attrs = _config_attrs(TINY_DEFAULTS))

def _donner_config_repo_impl(rctx):
    rctx.file("BUILD.bazel", 'exports_files(["config.bzl"])\n')
    rctx.file("config.bzl", """\
DONNER_CONFIG = {{
    "renderer": {renderer},
    "filters": {filters},
    "scripting": {scripting},
    "text": {text},
    "text_full": {text_full},
    "threading": {threading},
    "webp": {webp},
}}
""".format(
        renderer = repr(rctx.attr.renderer),
        filters = repr(rctx.attr.filters),
        scripting = repr(rctx.attr.scripting),
        text = repr(rctx.attr.text),
        text_full = repr(rctx.attr.text_full),
        threading = repr(rctx.attr.threading),
        webp = repr(rctx.attr.webp),
    ))

_donner_config_repo = repository_rule(
    implementation = _donner_config_repo_impl,
    attrs = _config_attrs(_DEFAULTS),
)

def _tag_config(tag):
    return dict(
        renderer = tag.renderer,
        filters = tag.filters,
        scripting = tag.scripting,
        text = tag.text,
        text_full = tag.text_full,
        threading = tag.threading,
        webp = tag.webp,
    )

def resolve_config(modules):
    """Selects the configuration from the tags of the root module.

    Args:
      modules: The modules that use the extension, as in `module_ctx.modules`. If the root module
        has several tags of one kind, the last one applies.

    Returns:
      A struct with `config`, a dict with a value for each option, and `error`, a message or None.
    """
    configure_tags = []
    tiny_tags = []
    for mod in modules:
        if mod.is_root:
            configure_tags = mod.tags.configure
            tiny_tags = mod.tags.tiny
    if configure_tags and tiny_tags:
        return struct(config = None, error = "Use donner.configure() or donner.tiny(), not both")
    tags = configure_tags or tiny_tags
    config = _tag_config(tags[-1]) if tags else dict(_DEFAULTS)
    if config["renderer"] == "geode" and not config["threading"]:
        return struct(
            config = None,
            error = 'renderer="geode" (the default) requires threading = True. To build without ' +
                    'threads, set renderer = "tiny_skia".',
        )
    return struct(config = config, error = None)

def _donner_impl(module_ctx):
    result = resolve_config(module_ctx.modules)
    if result.error:
        fail(result.error)

    _donner_config_repo(name = "donner_config", **result.config)

donner = module_extension(
    implementation = _donner_impl,
    tag_classes = {
        "configure": _configure,
        "tiny": _tiny,
    },
)
