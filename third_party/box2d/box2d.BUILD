# Bazel overlay for Box2D v3 (C API), pinned by release tag archive and sha256 in MODULE.bazel.
load("@rules_cc//cc:defs.bzl", "cc_library")

cc_library(
    name = "box2d",
    srcs = glob([
        "src/*.c",
        "src/*.h",
    ]),
    hdrs = glob(["include/box2d/*.h"]),
    copts = [
        "-std=gnu17",  # clock_gettime and other POSIX declarations.
        "-w",  # Third-party code; its warnings are not ours to fix.
    ] + select({
        # WebAssembly builds without -msimd128, so use Box2D's scalar math.
        "@platforms//cpu:wasm32": ["-DBOX2D_DISABLE_SIMD"],
        "//conditions:default": [],
    }),
    includes = ["include"],
    visibility = ["//visibility:public"],
)
