#!/usr/bin/env bash
set -euo pipefail

# Builds one part of //... for github_hosted_nightly.yml. The parts together build every target.
#
#   sanitizers  The sanitizer variants, which compile with flags of their own, of all packages.
#   web         The rest of the editor's and the renderer's WebAssembly packages.
#   editor      The rest of the editor's packages.
#   core        Everything else.
#
# Each part builds its targets with the default linker and then again with gold. The build with gold
# repeats Bazel's analysis and the links, but not the compiles. The sanitizer variants get other
# output directories with another linker, so their compiles come back from the disk cache that the
# workflow sets up.
#
# A failed build does not stop the one after it, so each reports its own result.
#
# The precompiled header is off so that a missing #include fails here (docs/building.md).

# Keep these in step with SANITIZER_VARIANTS in build_defs/sanitizer_variants.bzl. A variant that
# is missing here is built by the other parts, which then take longer.
sanitizer_tags=(sanitizer_asan sanitizer_tsan)
wasm_packages=(//donner/editor/wasm/... //donner/svg/renderer/wasm/...)
editor_packages=(//donner/editor/... //tools/mcp-servers/editor-control/...)

joined="$(IFS=,; echo "${sanitizer_tags[*]}")"
filter="--build_tag_filters=-${joined//,/,-}"
case "${1:-}" in
  sanitizers)
    filter="--build_tag_filters=${joined}"
    patterns=(//...)
    ;;
  web)
    patterns=("${wasm_packages[@]}")
    ;;
  editor)
    patterns=("${editor_packages[@]}" "${wasm_packages[@]/#/-}")
    ;;
  core)
    patterns=(//... "${editor_packages[@]/#/-}" "${wasm_packages[@]/#/-}")
    ;;
  *)
    echo "usage: $0 sanitizers|web|editor|core" >&2
    exit 2
    ;;
esac

build() {
  bazelisk build --config=ci --//build_defs/pch:mode=off "$@" "$filter" -- "${patterns[@]}"
}

status=0
build || status=$?
build --linkopt=-fuse-ld=gold || status=$?
exit "$status"
