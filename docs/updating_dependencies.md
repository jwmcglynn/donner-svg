# Updating Dependencies {#UpdatingDependencies}

Pin third-party dependencies to an upstream release tag or version rather than a bare commit.
Renovate follows releases, and for a dependency it tracks, a bare commit pin makes it propose every
upstream commit instead. Bazel modules take `bazel_dep` versions from the Bazel Central Registry.
A dependency fetched outside the registry, in `third_party/bazel/non_bcr_deps.bzl` for development
only or in `MODULE.bazel` for libwebp, HarfBuzz, woff2 and QuickJS-NG, names its release tag or release asset,
and is bumped by hand under the same rule. When one also needs a content pin, fetch the release's
published asset, or its tag source archive if it publishes none, with its `sha256` rather than
replacing the tag with a commit.

GitHub Actions `uses:` references in `.github/` follow Renovate's digest-plus-SemVer pattern: pin
each external action to the immutable 40-character commit SHA of its release tag with an inline
version comment (`uses: owner/action@<40-char-sha> # vX.Y.Z`), paired with
`"helpers:pinGitHubActionDigestsToSemver"` in `renovate.json`. That prevents mutable-tag supply
chain drift while keeping Renovate tracking SemVer releases rather than arbitrary upstream commits.

A few older pins still name a commit: the `git_override` blocks for `bloaty` and `imgui` in
`MODULE.bazel` and for `stb` and `imgui` in `examples/MODULE.bazel`, `bazel_clang_tidy` in
`third_party/bazel/non_bcr_deps.bzl`, and the Google Fonts files in
`third_party/google_fonts/fonts.bzl`. The CMake generator, `tools/cmake/gen_cmakelists.py`, also
fetches every dependency by commit: googletest, nlohmann_json, zlib, rules_cc and pixelmatch-cpp17
by the commit recorded for the release `MODULE.bazel` selects, and the generator fails if
`MODULE.bazel` moves to another release; absl and EnTT by fixed revisions; brotli by its release
archive and woff2 by the commit of its release tag, and the generator fails if `MODULE.bazel` moves
either to another release. These predate this rule; do not copy them, and ask the
operator before adding a dependency that has no usable release.

## Emscripten

Donner's WebAssembly modules (the editor and the standalone renderer packages) statically link the
Emscripten runtime, and each WebAssembly package's NOTICE carries its license texts. They are
checked in under `third_party/licenses/` as copies from the Emscripten release that the `emsdk`
module pins. When the `emsdk` version changes, replace each file with the new release's copy and
update `_EMSCRIPTEN_VERSION` in `third_party/licenses/BUILD.bazel`:

| File | Path in the Emscripten release |
| --- | --- |
| `emscripten.LICENSE.txt` | `LICENSE` |
| `musl.COPYRIGHT.txt` | `system/lib/libc/musl/COPYRIGHT` |
| `libcxx.LICENSE.txt` | `system/lib/libcxx/LICENSE.TXT` |
| `libcxxabi.LICENSE.txt` | `system/lib/libcxxabi/LICENSE.TXT` |
| `compiler-rt.LICENSE.txt` | `system/lib/compiler-rt/LICENSE.TXT` |
| `llvm-libc.LICENSE.txt` | `system/lib/llvm-libc/LICENSE.TXT` |

`//tools:release_and_fuzz_workflow_policy_tests` fails while the two versions differ, and
`//donner/editor/wasm:editor_wasm_notice_tests` and
`//donner/svg/renderer/wasm:renderer_wasm_notice_tests` fail if a WebAssembly NOTICE loses one of
the components. Check the release for runtime libraries that this list does not cover yet.

Another compiler can also change how much of the browser's stack each function needs. The values in
`donner/script/QuickJsCallStack.cc` leave about 5% of room for that, and only for the functions of
today. So do this after each update:

1. Run `//donner/script/tests/wasm:script_call_stack_test`. It notices when calls into Donner need more
   stack, or when the compiler inlines other functions of the script engine.
2. Run `chromium_script_call_stack_test`, `firefox_script_call_stack_test` and
   `webkit_script_call_stack_test` in `//donner/editor/wasm/tests`. They fail if a browser does not have
   the stack for twice the depth that the limit allows.
3. Calculate the values again from the new modules, both with JSPI and with Asyncify, as step 5 under
   "QuickJS-NG" below says. The tests run only some of the scripts that are possible.

## libwebp

Donner builds the decoder and demuxer of libwebp from the upstream release archive with
`third_party/BUILD.libwebp`, so that every module that depends on Donner compiles it with the same
settings. `tools/cmake/gen_cmakelists.py` reads the archive from `MODULE.bazel` and the source lists
from that BUILD file. To move to another release:

1. Update the archive in `MODULE.bazel`, and the source lists from upstream's `src/*/Makefile.am`.
   Upstream's source must still allocate only through `src/utils/utils.c`.
2. Regenerate the names in `donner/svg/resources/WebpLibrarySymbols.h`: compile the listed sources
   with the options that `WebpLibraryConfig.h` defines but without the renames, once for arm64 and
   once for x86-64, and list their external symbols with `llvm-nm --defined-only -g -j`, sorted and
   without duplicates. With the header, every external symbol must start with `donner_libwebp_`; the
   two that are macros in upstream's own headers are renamed in `WebpLibraryConfig.h`.
3. Check the sizes in `WebpWorkingMemory::LimitForDimensions` against the decoder's allocations,
   and that `webp_animation_tests` still indexes as many frames as `ImageAnimationLimits` admits.
4. Update the version in `third_party/licenses/BUILD.bazel`.

## QuickJS-NG

Donner builds the engine of QuickJS-NG, without its library for files and processes, from the
release tag's source archive with `third_party/BUILD.quickjs`. A patch makes the engine check its
time limit inside built-in functions, which upstream does not do, and adds `JS_RequestInterrupt` for
the memory limit. A second patch lets the parser handle all levels of binary operators in a loop, so
nested expressions need less stack. A third one makes the parser keep the error of a limit that it
reaches while it looks ahead. A fourth one gives Donner the address of `JS_CallInternal` and a check of
the stack limit in WebAssembly. A fifth one lets the compiler put small functions of the parser into
their callers there, and parses the first operand of `&&`, `||` and `??` with fewer calls. To move to
another release:

1. Update the archive in `MODULE.bazel`, and the source list from upstream's `CMakeLists.txt`. Apply
   `third_party/patches/quickjs-check-time-in-built-ins.patch` to the new source. If the release has
   new built-in functions that loop over a length, over text or over large integers, add them to the
   patch and to `ScriptBuiltInTimeTest`. Then apply `quickjs-parse-operators-in-a-loop.patch`,
   `quickjs-keep-limit-error-in-parser.patch`, `quickjs-count-active-calls.patch`, and
   `quickjs-inline-small-parser-functions.patch`. If the release has a new binary operator, add it to
   `donner/script/tests/ScriptExpressions_tests.cc`. If the parser looks ahead in a new place, add code
   for it to `ScriptParserStopTest`.
2. Regenerate the names in `donner/script/QuickJsSymbols.h`: compile the listed `.c` files with the
   defines from `third_party/BUILD.quickjs` but without that header, and list their external symbols
   with `llvm-nm --defined-only -g -j`, sorted and without duplicates. With the header, every
   external symbol must start with `donner_quickjs_`.
3. Check that the functions which the engine calls outside itself, listed with `llvm-nm -u`, are
   still limited to memory, mathematics, text and threads. The one exception reads random numbers
   from the system, and `ScriptEngine` replaces it.
4. Check that `OnlyTheseGlobalsExist` in `donner/script/tests/ScriptEngine_tests.cc` still passes,
   and read the upstream changes for each global that is new.
5. Run `//donner/script/tests/wasm:script_call_stack_test`. It finds functions of the engine that need
   more of the browser's stack for calls than before. Then compare the depths that
   `donner/editor/wasm/tests/script-call-stack.spec.ts` prints in each browser with the earlier ones, and
   check the values in `donner/script/QuickJsCallStack.cc`. They depend on the number of local variables
   in the engine's compiled functions, so do the same after a change of its compiler options. To
   calculate the value for calls into Donner, search all ways from one function of a script to the next,
   also those that go through a function twice. A search that keeps only the best way to each function
   can miss a longer one, so its result is only a lower bound.
6. Update the version and the text of the license in `third_party/licenses`.

## rules_nodejs

`MODULE.bazel` names the version of `rules_nodejs`, but not the one of Node. Tests that run Node use the
newest Node 22 that the module lists, which is 22.23.4 in version 6.7.7. After an update, run
`//donner/script/tests/wasm:script_call_stack_test`. One of its checks calculates with the stack that
Node needs for a call, so another version of Node can change its result.

## clang-format

The C++ formatter is clang-format from the PyPI `clang-format` wheels, one per supported platform
(`clang_format_*` in `third_party/bazel/non_bcr_deps.bzl`), each pinned by its version-named file
and `sha256`. To move to another release:

1. Update every wheel's path and `sha256` from the release's PyPI file list, and the version in
   the URL template and comment.
2. Update `tools/format/clang_format_fixture_test.py` and
   `tools/format/testdata/divergent_constructs.formatted.cc.in` for the new version's output.
3. Reformat the repository with `tools/format/clang_format.sh -i` in the same change, so
   `bazel test //...` and the Lint lane pass, and afterwards add the resulting main commit to
   `.git-blame-ignore-revs`.

## ESLint

`//donner/editor/wasm/tests:js_lint_test` runs ESLint with the rules CodeFactor applies, so a
CodeFactor finding fails `bazel test //...` first. `eslint` and `@eslint/js` are pinned in
`donner/editor/wasm/tests/package.json` to the ESLint release that CodeFactor lists for its
analysis, and `globals` to the version that release's environments use. Renovate leaves these
three alone. When CodeFactor moves to another release, or changes its default configuration
(`.eslintrc.json` in `codefactor-io/default-configs`):

1. Update the versions in `package.json`, then regenerate `package-lock.json`
   (`npm install --package-lock-only --ignore-scripts`) and `pnpm-lock.yaml`
   (`pnpm install --lockfile-only --ignore-scripts`, pnpm 9 or later) in that directory.
2. Mirror any rule or environment change in `donner/editor/wasm/tests/eslint.config.mjs`, and
   fix new findings in the same change.

## Bazel LLVM Toolchain

Donner uses `toolchains_llvm` from the Bazel Central Registry. To update it, bump its version in
`MODULE.bazel`:

```py
bazel_dep(name = "toolchains_llvm", version = "...", dev_dependency = True)
```

A `single_version_override` after it applies
`third_party/patches/toolchains_llvm-libcxx-compile-headers.patch` to whichever release the
`bazel_dep` resolves to. It sets no version, so a version bump keeps the patch. If a new release no
longer accepts the patch, the bump fails while fetching the module; refresh the patch against that
release. Only Bazel releases before 9 read the filegroup it changes.

The LLVM release itself is selected by `llvm_version` in each `llvm.toolchain(...)` call that
follows: the host toolchain and the two Linux exec-platform toolchains. Keep all three on the same
release.

To test changes to `toolchains_llvm` locally, clone it next to the `donner` directory, comment out
the `single_version_override` (a module takes only one override, and the local copy does not get the
patch), and uncomment the `local_path_override` block below it in `MODULE.bazel`:

```py
local_path_override(
    module_name = "toolchains_llvm",
    path = "../toolchains_llvm",
)
```
