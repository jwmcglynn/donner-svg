"""The flags of each sanitizer variant, shared by its transition and checked against .bazelrc.

A sanitizer variant of a test builds the test and everything it links with the compile and link
options of the matching `.bazelrc` config (`--config=asan` or `--config=tsan`), minus the toolchain
selection: the variant inherits the toolchain of the invocation, which in CI is already the
hermetic LLVM toolchain. //build_defs:sanitizer_variants_tests checks every flag of those configs
against these lists, so a change to one must change the other, and checks the test environment
against its list of deliberate differences. A variant runs only in an invocation without a
sanitizer config of its own (//build_defs:sanitizer); elsewhere it is incompatible and skipped.
"""

SANITIZER_VARIANTS = {
    "asan": struct(
        features = ["asan"],
        copts = [
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-gline-tables-only",
            "-fsanitize-address-use-after-scope",
            "-fno-sanitize=vptr,function",
        ],
        linkopts = [
            "-ldl",
            "-fsanitize=address,undefined",
            "-fno-sanitize=vptr,function",
        ],
        # Leak detection is off: LeakSanitizer stops the process with ptrace at exit, which the
        # self-hosted lane's remote test sandbox blocks, so every ASan variant would hang there.
        # The hosted lane shares this definition, so leak detection is off on both. Memory-safety
        # checks are unaffected, and the nightly ASan lane still checks leaks. The variant launcher
        # resolves the runfiles placeholder to the active execution toolchain's llvm-symbolizer.
        test_env = {
            "ASAN_OPTIONS": "detect_leaks=0",
            "ASAN_SYMBOLIZER_PATH": "_donner_sanitizer/llvm-symbolizer",
        },
        disable_tracy = False,
    ),
    "tsan": struct(
        features = [],
        copts = [
            "-fsanitize=thread",
            "-fno-omit-frame-pointer",
            "-gline-tables-only",
        ],
        linkopts = [
            "-ldl",
            "-fsanitize=thread",
        ],
        test_env = {
            "TSAN_OPTIONS": "halt_on_error=1:second_deadlock_stack=1:external_symbolizer_path=_donner_sanitizer/llvm-symbolizer",
        },
        # Tracy starts threads before main() that race its own allocator. Reporting that race
        # deadlocks with the dynamic loader.
        disable_tracy = True,
    ),
}

# Native CI emits sanitizer variants after the package's own rules. A None test list includes
# every eligible test in that package. Manual and fuzzer corpus tests have separate scheduling.
SANITIZER_VARIANT_PACKAGES = {
    "donner/base": (
        struct(
            sanitizers = ("tsan",),
            test_names = ("mutex_tests",),
            shard_count = None,
        ),
        struct(
            sanitizers = ("asan", "tsan"),
            test_names = ("sanitizer_symbolizer_tests",),
            shard_count = None,
        ),
    ),
    "donner/base/tasks": struct(
        sanitizers = ("asan", "tsan"),
        test_names = None,
        shard_count = None,
    ),
    "donner/script": (
        struct(
            sanitizers = ("asan",),
            test_names = None,
            shard_count = None,
        ),
        struct(
            sanitizers = ("tsan",),
            test_names = ("script_concurrency_tests",),
            shard_count = None,
        ),
    ),
    "donner/svg/components/style": struct(
        sanitizers = ("tsan",),
        test_names = ("style_parallel_tests",),
        # Keep the sanitizer runs within the existing TestRunner deadline.
        shard_count = 4,
    ),
    "donner/benchmarks": struct(
        sanitizers = ("tsan",),
        test_names = ("css_cascade_renderer_options_tests",),
        shard_count = None,
    ),
    # The slow tests below have enough parts that each takes about half of its time limit or less on
    # a normal day, so a busy machine does not end it. `render_worker_e2e_tests` needs five: with
    # two, three or four, two of its longest cases run in the same part.
    "donner/editor/tests": (
        struct(
            sanitizers = ("tsan",),
            test_names = ("render_worker_tests", "render_worker_compositing_tests"),
            shard_count = 2,
        ),
        struct(
            sanitizers = ("tsan",),
            test_names = ("render_worker_coordinator_tests",),
            shard_count = 3,
        ),
        struct(
            sanitizers = ("tsan",),
            test_names = ("render_worker_e2e_tests",),
            shard_count = 5,
        ),
    ),
    "donner/svg/renderer/tests": struct(
        sanitizers = ("tsan",),
        test_names = ("renderer_options_tests",),
        shard_count = 2,
    ),
    "donner/svg/resources": struct(
        sanitizers = ("tsan",),
        test_names = ("webp_first_decode_tests",),
        shard_count = None,
    ),
    "donner/svg/source/tests": struct(
        sanitizers = ("tsan",),
        test_names = ("source_view_threads_tests",),
        shard_count = None,
    ),
    "donner/svg/tests": struct(
        sanitizers = ("tsan",),
        test_names = (
            "event_dispatch_tests",
            "svg_document_concurrency_tests",
            "svg_element_lifetime_tests",
        ),
        shard_count = 2,
    ),
    "donner/svg/tool": struct(
        sanitizers = ("tsan",),
        test_names = ("donner_svg_tool_threads_tests",),
        shard_count = 2,
    ),
}
