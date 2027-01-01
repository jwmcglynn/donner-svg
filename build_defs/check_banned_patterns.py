#!/usr/bin/env python3
"""
Check source files for banned language patterns documented in
docs/coding_style.md "Language and Library Features".

Catches escapes like PR #415 where a `long long` template specialization
collided with a `std::int64_t` one on macOS (where int64_t IS long long)
but not on 64-bit Linux (where int64_t is long).

Rules enforced:
  - No `long long` type: use std::int64_t / std::uint64_t / std::size_t
  - No bare abort() in the browser GPU owner, editor worker and frame-driver sources: name the
    site with donner::FatalAbort
  - No `std::aligned_storage`: use alignas(T) on a byte buffer
  - No `std::aligned_union`: same reason
  - No user-defined literal operators (operator"" _foo): use named helpers
  - No `XMLQualifiedNameRef` / `RcStringOrRef` return types: return owning values instead
    These C++-specific rules apply to C++/ObjC++ source files.
  - No typographic hyphens/dashes, smart quotes, or hidden Unicode whitespace
  - No imgui / GLFW / Tracy headers outside `donner/editor/**` (path-scoped)
  - No ImGui `AddImageQuad`: present document textures through direct framebuffer composition
  - No direct TreeComponent structural mutation outside approved low-level code
  - No hand-rolled XML markup scanning in non-test C++: a find/rfind/starts_with/compare-style
    call whose argument is a markup literal ("<...", ">", "/>", "-->", "]]>", "?>", "url(#",
    '<' or '>'). Existing sites are capped per file by _XML_SCAN_ALLOWLIST.
  - No unreviewed GPU readback calls (.takeSnapshot / ->takeSnapshot / .takeSnapshotInterruptibly
    / ->takeSnapshotInterruptibly) in non-test production C++ under donner/svg/ and donner/editor/.
    Existing audited sites are capped per file by _GPU_READBACK_ALLOWLIST.
  - No new or worsened supported C++ function or method definition above the local
    decision-point complexity limit
  - C++ comments follow the comment policy in AGENTS.md "Coding Style":
      - A comment that starts with SPEC:, INVARIANT:, WORKAROUND: or ADR: has what that prefix
        needs: a body; for WORKAROUND: also a link and a removal condition; for ADR: only the path
        of an existing docs/design_docs/ page, the one design-doc citation a comment may make.
      - No TODO/FIXME/HACK marker, in Doxygen too, without an issue link and a removal condition.
        Existing sites are capped per file by _UNLINKED_TODO_ALLOWLIST.
      - With --comment-baseline-ref, no new or edited comment without one of the four prefixes or
        a linked TODO. Doxygen, license and generated-code headers, argument-name comments, scope
        closers, empty `//` comments and tool directives (NOLINT, clang-format, IWYU, LCOV) are
        exempt.
      - No unprefixed comment at all, old or new, under _CLASSIFIED_COMMENT_PATHS.
      - Test files need no prefix yet, unless a _CLASSIFIED_COMMENT_PATHS entry names a test path.

Usage:
  python3 build_defs/check_banned_patterns.py            # Check all files
  python3 build_defs/check_banned_patterns.py FILE...    # Check specific files
"""

from __future__ import annotations

import argparse
import bisect
import functools
import os
import posixpath
import re
import subprocess
import sys
import unicodedata
from collections import Counter
from pathlib import Path
from typing import Dict, List, NamedTuple, Tuple


class _Rule(NamedTuple):
    pattern: re.Pattern
    description: str
    remediation: str
    # Path prefixes (forward-slash) where this rule does NOT apply.
    # Empty tuple means no exemptions.
    exempt_path_prefixes: Tuple[str, ...] = ()
    # Empty tuple means no path restriction; otherwise match a listed source subtree.
    applicable_path_prefixes: Tuple[str, ...] = ()


# Browser runtime code whose aborts a release WebAssembly build otherwise reports only as a bare
# "Aborted()": the browser GPU backend and editor module packages, plus the editor sources that
# run in the browser. The rest of donner/editor is shared with the native editor.
_NAMED_ABORT_PATHS = (
    "donner/editor/BrowserFileDialog.cc",
    "donner/editor/FrameCallbackAdmission.h",
    "donner/editor/WholeAppWorkerBridge.cc",
    "donner/editor/main.cc",
    "donner/editor/wasm/",
    "donner/gpu/browser/",
    "donner/svg/renderer/geode/GeodeBrowserRoot.cc",
)

_RULES: List[_Rule] = [
    _Rule(
        pattern=re.compile(r"(?<![\w.>])(?:std::)?abort\s*\(\s*\)"),
        description="bare abort in browser runtime code",
        remediation=(
            "Call donner::FatalAbort(\"<unique.site>\", {{\"name\", value}}) from "
            "donner/base/FatalAbort.h: a release WebAssembly build reports a plain abort() only "
            "as \"Aborted()\", with no site or thread."
        ),
        applicable_path_prefixes=_NAMED_ABORT_PATHS,
    ),
    _Rule(
        pattern=re.compile(r"\brequiresTextureSnapshotPresentation\s*\("),
        description="compositor depends on presentation handoff policy",
        remediation=(
            "Use supportsTextureSnapshotCompositing() for GPU payload capture and composition. "
            "Worker-to-UI transport policy does not describe same-worker GPU capability; "
            "do not select CPU readback/upload because presentation uses a different worker."
        ),
        exempt_path_prefixes=("_tests.cc",),
        applicable_path_prefixes=("donner/svg/compositor/",),
    ),
    _Rule(
        pattern=re.compile(r"\blong\s+long\b"),
        description="`long long` type",
        remediation=(
            "Use std::int64_t / std::uint64_t (width-portable) - int64_t is long long on macOS "
            "but long on Linux, causing template specialization collisions (see PR #415)."
        ),
    ),
    _Rule(
        pattern=re.compile(r"\bstd::aligned_storage\b"),
        description="std::aligned_storage",
        remediation=(
            "Use `alignas(T) std::byte buffer[N * sizeof(T)]` instead - aligned_storage is "
            "deprecated in C++23."
        ),
    ),
    _Rule(
        pattern=re.compile(r"\bstd::aligned_union\b"),
        description="std::aligned_union",
        remediation="Use `alignas` on a byte buffer instead - aligned_union is deprecated in C++23.",
    ),
    _Rule(
        pattern=re.compile(r"\boperator\s*\"\"\s*_[A-Za-z_][A-Za-z0-9_]*"),
        description="user-defined literal operator",
        remediation="Use a named helper function (e.g. `RgbHex(0xFF0000)` instead of `0xFF0000_rgb`).",
    ),
    _Rule(
        pattern=re.compile(
            r'#\s*include\s*[<"](?:imgui(?:[_/][^>"]*)?\.h|GLFW/[^>"]+|Tracy[A-Za-z]*\.h)[>"]'
        ),
        description="editor-only third-party header outside donner/editor/**",
        remediation=(
            "imgui, GLFW, and Tracy headers are only allowed under donner/editor/** "
            "(plus the //examples:svg_viewer demo binary). If you need this functionality "
            "elsewhere, expose a Donner-internal abstraction in donner/editor/ and depend "
            "on that."
        ),
        # `examples/svg_viewer` covers the canonical //examples:svg_viewer
        # demo binary that wires the editor TextEditor + AsyncSVGDocument
        # together for live demos. `examples/geode_embed` is the Geode
        # embedding reference app, whose GLFW window demonstrates how a host
        # presents Geode through its native GPU device. `examples/svg_video.cc`
        # plays its clip in such a window when built with Geode. New non-editor
        # consumers of these headers must add an explicit exemption (and a
        # justification).
        exempt_path_prefixes=(
            "donner/editor/",
            "examples/svg_viewer",
            "examples/geode_embed",
            "examples/svg_video.cc",
        ),
    ),
    _Rule(
        pattern=re.compile(
            r'#\s*include\s*[<"](?:donner/svg/components/|donner/base/xml/components/)'
        ),
        description="ECS-internal component header from outside donner/svg or donner/base",
        remediation=(
            "donner/svg/components/** and donner/base/xml/components/** are ECS-internal "
            "implementation details of the SVG pipeline. External consumers (including "
            "//donner/editor) must go through the public SVGElement / SVGGraphicsElement / "
            "SVGGeometryElement / XMLNode APIs instead. If your callsite legitimately "
            "needs a new piece of state from the ECS, add a public accessor to the "
            "SVGElement subclass rather than reaching into the component."
        ),
        # Only donner/svg and donner/base are allowed to include these
        # component headers. Notably the editor, examples, and any future
        # non-core consumer must go through the SVG public API surface.
        # The renderer bakeoff's paint resolver is a RendererInterface backend
        # like the in-tree renderers: the interface hands it gradient
        # references whose resolved geometry and stops live on these
        # components, so it reads them the same way the in-tree backends do.
        exempt_path_prefixes=(
            "donner/svg/",
            "donner/base/",
            "benchmarks/renderer_bakeoff/harness/PaintResolver.",
        ),
    ),
    _Rule(
        pattern=re.compile(
            r"\bSVGParser::Parse(?:SVG|XMLDocument)\s*\("
            r"(?![^;]*\b(?:EditorParseOptions\(\)|PreviewCopyParseOptions\())"
        ),
        description="SVG parsed in the editor without EditorParseOptions()",
        remediation=(
            "Pass EditorParseOptions() from donner/editor/EditorParseOptions.h. With the default "
            "options, the scripts of the user's file run and change it, and undo cannot replay them."
        ),
        exempt_path_prefixes=("/tests/",),
        applicable_path_prefixes=("donner/editor/",),
    ),
    _Rule(
        pattern=re.compile(r"\bAddImageQuad\s*\("),
        description="ImGui AddImageQuad texture presentation",
        remediation=(
            "Do not present document textures through ImGui quadrilateral draws. Compose document "
            "pixels through the editor's direct framebuffer path or into an explicit intermediate "
            "texture so document pixels and direct overlays share the same presentation space."
        ),
    ),
    _Rule(
        pattern=re.compile(r"\.createRenderPipeline\b|\.createComputePipeline\b"),
        description="wgpu pipeline construction outside GeodeDevice",
        remediation=(
            "wgpu-native retains every `wgpu::RenderPipeline` / `wgpu::ComputePipeline` it "
            "ever constructs internally - `wgpuDevicePoll(wait=true)` does NOT drain the "
            "pending-destroy queue for pipelines. Constructing pipelines per-frame or "
            "per-renderer leaks ~100 KB each until the driver's `maxMemoryAllocationCount` "
            "trips (Mesa lavapipe) or the process hangs (Mesa llvmpipe). See issue #575.\n"
            "    Allowed sites: GeodePipeline.cc, GeodeImagePipeline.cc, GeodeFilterEngine.cc. "
            "All pipelines must be owned by `GeodeDevice` so every renderer that shares the "
            "device reuses them. If you need a new pipeline class, add ownership to "
            "`GeodeDevice::Impl` and expose it via a `GeodeDevice` accessor - do not call "
            "`createRenderPipeline` / `createComputePipeline` from anywhere else."
        ),
        # These are the only files that legitimately call the wgpu pipeline
        # constructors - they are the pipeline *classes* themselves, owned
        # end-to-end by GeodeDevice. GeoEncoder_tests / GeodeShaders_tests
        # construct test fixtures that compile pipelines for shader-only
        # validation; they're exempt because the test binary's wgpu::Device
        # goes away at process exit, not during the test run.
        # donner/gpu/** is the Donner-owned GPU runtime:
        # `donner::gpu::Device::createRenderPipeline` / `createComputePipeline` are that
        # runtime's own validated APIs, not wgpu-native pipeline constructors, and its recording
        # backend never touches a driver. Pipeline ownership rules for that runtime are enforced
        # by its Device API and model tests.
        # GeodeWgpuAdapterDevice.cc is the Linux test-only wgpu reference: its `onCreate*Pipeline`
        # hooks are the wgpu translation of those validated APIs, and the pipelines it constructs
        # are the same GeodeDevice-owned singletons (the pipeline classes cache the handles; the
        # reference slot-owns the wgpu objects for the device's lifetime).
        exempt_path_prefixes=(
            "donner/svg/renderer/geode/GeodePipeline.cc",
            "donner/svg/renderer/geode/GeodeImagePipeline.cc",
            "donner/svg/renderer/geode/GeodeFilterEngine.cc",
            "donner/svg/renderer/geode/GeodeCheckerboardPipeline.cc",
            "donner/svg/renderer/geode/GeodeWgpuAdapterDevice.cc",
            "donner/svg/renderer/geode/tests/GeoEncoder_tests.cc",
            "donner/svg/renderer/geode/tests/GeodeShaders_tests.cc",
            "donner/gpu/",
        ),
    ),
    _Rule(
        pattern=re.compile(
            r"\.(?:insertBefore|appendChild|replaceChild|removeChild|remove)\s*\(\s*"
            r"[^;\n)]*registry"
        ),
        description="direct TreeComponent structural mutation outside TreeMutation",
        remediation=(
            "Use donner::svg::components::TreeMutation for SVG DOM tree edits so dirty flags, "
            "detached-node lifetime, collection, and mutation revisions stay coherent. "
            "TreeComponent remains only the low-level link container for XML internals, "
            "TreeMutation, and audited shadow-tree internals."
        ),
        exempt_path_prefixes=(
            "donner/base/xml/",
            "donner/svg/components/TreeMutation.cc",
            "donner/svg/components/shadow/ShadowTreeSystem.cc",
            "_tests.",
            "tests/",
        ),
    ),
]


class _BannedCharacter(NamedTuple):
    character: str
    description: str
    remediation: str


_BANNED_CHARACTERS: List[_BannedCharacter] = [
    _BannedCharacter(
        "\u00ad",
        "soft hyphen",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2010",
        "typographic hyphen",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2011",
        "non-breaking hyphen",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2012",
        "figure dash",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2013",
        "en dash",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2014",
        "em dash",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
    _BannedCharacter(
        "\u2015",
        "horizontal bar",
        "Use ASCII '-' in source text; spell intentional Unicode as an escaped code point.",
    ),
]

_BANNED_CHARACTERS += [
    _BannedCharacter(
        chr(codepoint),
        "smart quote",
        "Use ASCII quotes in source text; spell intentional Unicode as an escaped code point.",
    )
    for codepoint in range(0x2018, 0x2020)
]

_HIDDEN_WHITESPACE_CODEPOINTS = (
    0x00A0,  # NO-BREAK SPACE
    0x1680,  # OGHAM SPACE MARK
    0x180E,  # MONGOLIAN VOWEL SEPARATOR
    *range(0x2000, 0x2010),
    0x2028,  # LINE SEPARATOR
    0x2029,  # PARAGRAPH SEPARATOR
    0x202F,  # NARROW NO-BREAK SPACE
    0x205F,  # MEDIUM MATHEMATICAL SPACE
    0x2060,  # WORD JOINER
    0x3000,  # IDEOGRAPHIC SPACE
    0xFEFF,  # ZERO WIDTH NO-BREAK SPACE
)

_BANNED_CHARACTERS += [
    _BannedCharacter(
        chr(codepoint),
        "hidden Unicode whitespace",
        "Use ASCII space/tab/newline in source text; spell intentional Unicode as an escaped "
        "code point.",
    )
    for codepoint in _HIDDEN_WHITESPACE_CODEPOINTS
]

_BANNED_CHARACTER_BY_CHAR: Dict[str, _BannedCharacter] = {
    character.character: character for character in _BANNED_CHARACTERS
}
_BANNED_CHARACTER_RE = re.compile(
    "[" + "".join(re.escape(character) for character in _BANNED_CHARACTER_BY_CHAR) + "]"
)


# One C++ lexeme that can hide code or markup text: a comment, a raw string, or a literal.
# Whichever starts first wins, so a comment marker inside a literal is text, and so is a quote
# inside a comment. A backslash at the end of a line continues a line comment.
# A quote after an identifier character is a digit separator (1'000) unless that identifier is an
# encoding prefix (L'<').
_CPP_LEXEME_RE = re.compile(
    r"(?P<comment>//(?:\\\n|[^\n])*|/\*.*?(?:\*/|\Z))"
    r'|(?<![\w])(?:u8|u|U|L)?R"(?P<delimiter>[^()\\\s"]{0,16})\(.*?(?:\)(?P=delimiter)"|\Z)'
    r'|(?:(?<![\w])(?:u8|u|U|L))?"(?:\\.|[^"\\\n])*"?'
    r"|(?:(?<![\w])|(?<=\bu8)|(?<=\b[uUL]))'(?:\\.|[^'\\\n])*'?",
    re.DOTALL,
)
_INCLUDE_OR_CPP_LEXEME_RE = re.compile(
    r'(?P<include>#[ \t]*include[ \t]*(?:"[^"\n]*"|<[^>\n]*>))|' + _CPP_LEXEME_RE.pattern,
    re.DOTALL,
)


def _strip_comments_and_strings(text: str) -> str:
    """Remove comments and quoted literals but preserve line counts.

    `#include "..."` directives are preserved verbatim so include-path rules
    can match against the filename - otherwise the quoted include path would
    be stripped to `""` along with every other string literal.
    """

    def replace(lexeme: re.Match) -> str:
        if lexeme.group("include") is not None:
            return lexeme.group(0)
        replacement = "" if lexeme.group("comment") is not None else '""'
        return replacement + "\n" * lexeme.group(0).count("\n")

    return _INCLUDE_OR_CPP_LEXEME_RE.sub(replace, text)


_NOLINT_RE = re.compile(r"//\s*NOLINT\(banned_patterns(?::[^)]*)?\)")
_CPP_EXTS = {".cc", ".cpp", ".h", ".hpp", ".mm"}
_C_COMMENT_EXTS = _CPP_EXTS | {".cjs", ".js", ".mjs", ".ts", ".tsx", ".wgsl"}
_HASH_COMMENT_EXTS = {".bzl", ".py", ".sh"}
_SOURCE_EXTS = _CPP_EXTS | {
    ".bzl", ".cjs", ".css", ".html", ".js", ".mjs", ".py", ".sh", ".ts", ".tsx", ".wgsl"
}
_EXCLUDED_DIRECTORY_NAMES = {".git", "node_modules", "third_party"}
_EXCLUDED_DIRECTORY_PREFIXES = ("bazel-",)

_HASH_LEXEME_RE = re.compile(
    r"(?P<comment>#[^\n]*)"
    r'|"""(?:\\.|[^\\])*?"""'
    r"|'''(?:\\.|[^\\])*?'''"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'",
    re.DOTALL,
)
_COMMENT_PLANNING_REF_RE = re.compile(
    r"(?:docs/design_docs/\d{4}|design_docs/\d{4}"
    r"|\b(?:design[- ]doc|design|doc)\s+0\d{3}\b"
    r"|(?<![.\w])0\d{3}-[a-z][a-z0-9_]*\b"
    r"|\bMilestone\s+\d+\b"
    r"|\bM\d+\.\d+\b"
    r"|\bM\d-[A-Z]\b)",
    re.IGNORECASE,
)
_COMMENT_PLANNING_EXEMPT_PATHS = (
    "build_defs/check_banned_patterns.py",
    "build_defs/check_banned_patterns_tests.py",
)
_COMMENT_PLANNING_DESCRIPTION = "design-doc or milestone reference in code comment"
_COMMENT_PLANNING_REMEDIATION = (
    "State the invariant, constraint, or measured fact directly in the comment instead of citing "
    "design-doc numbers or milestone labels."
)


def _comment_lexemes(raw: str, suffix: str) -> List[Tuple[int, str]]:
    """Return the (start offset, text with its markers) of every comment."""
    if suffix in _C_COMMENT_EXTS:
        lexeme_re = _CPP_LEXEME_RE
    elif suffix in _HASH_COMMENT_EXTS:
        lexeme_re = _HASH_LEXEME_RE
    else:
        return []
    return [
        (lexeme.start(), lexeme.group("comment"))
        for lexeme in lexeme_re.finditer(raw)
        if lexeme.group("comment") is not None
    ]


def _check_comment_planning_references(
    raw: str,
    raw_lines: List[str],
    comment_lexemes: List[Tuple[int, str]],
    posix_path: str,
    adr_pointer_offsets: frozenset[int],
) -> List[Tuple[int, str, str]]:
    """Flag design-doc numbers and milestone labels inside source comments.

    `adr_pointer_offsets` are the start offsets of the comments that are only an `ADR:` pointer.
    """
    if any(posix_path.endswith(path) for path in _COMMENT_PLANNING_EXEMPT_PATHS):
        return []

    errors: List[Tuple[int, str, str]] = []
    for start, comment in comment_lexemes:
        if start in adr_pointer_offsets:
            continue
        match = _COMMENT_PLANNING_REF_RE.search(comment)
        if match is None:
            continue
        line = raw.count("\n", 0, start + match.start()) + 1
        if _is_suppressed(raw_lines, line):
            continue
        errors.append(
            (
                line,
                f"{_COMMENT_PLANNING_DESCRIPTION} (`{match.group(0)}`)",
                _COMMENT_PLANNING_REMEDIATION,
            )
        )
    return errors


def _is_suppressed(raw_lines: List[str], line: int) -> bool:
    # Check the match line and up to 2 lines after for a NOLINT marker
    # (clang-format may wrap the signature onto multiple lines).
    for offset in (0, 1, 2):
        idx = line - 1 + offset
        if 0 <= idx < len(raw_lines) and _NOLINT_RE.search(raw_lines[idx]):
            return True
    return False


def _format_codepoint(character: str) -> str:
    return f"U+{ord(character):04X} {unicodedata.name(character, 'UNKNOWN')}"


def _check_banned_characters(raw: str, raw_lines: List[str]) -> List[Tuple[int, str, str]]:
    """Check raw source text for banned typographic or hidden Unicode characters."""
    errors: List[Tuple[int, str, str]] = []
    for match in _BANNED_CHARACTER_RE.finditer(raw):
        line = raw.count("\n", 0, match.start()) + 1
        if _is_suppressed(raw_lines, line):
            continue
        banned_character = _BANNED_CHARACTER_BY_CHAR[match.group(0)]
        errors.append(
            (
                line,
                f"{banned_character.description} ({_format_codepoint(banned_character.character)})",
                banned_character.remediation,
            )
        )

    return errors

_REF_RETURN_RE = re.compile(
    r"""
    ^\s*
    (?:\[\[[^\]]+\]\]\s*)*
    (?:(?:static|inline|constexpr|friend|virtual)\s+)*
    (?P<type>
      (?:const\s+)?
      (?:
        std::optional\s*<\s*
        (?:(?:[A-Za-z_][A-Za-z0-9_]*)::)*(?:XMLQualifiedNameRef|RcStringOrRef)
        \s*>
        |
        (?:(?:[A-Za-z_][A-Za-z0-9_]*)::)*(?:XMLQualifiedNameRef|RcStringOrRef)
      )
      (?:\s*[&*])?
    )
    \s+
    (?P<name>(?:(?:[A-Za-z_][A-Za-z0-9_]*)::)*[A-Za-z_][A-Za-z0-9_]*)
    \s*\((?P<params>[^;{}]*)\)
    (?P<suffix>\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?(?:final\s*)?(?:;|\{))
    """,
    re.MULTILINE | re.VERBOSE,
)

_REF_RETURN_EXEMPT_PATHS = (
    # RcStringOrRef is the view/owning bridge type itself. Its substring helper intentionally
    # preserves the input lifetime model.
    "donner/base/RcStringOrRef.h",
)

_MAX_METHOD_DECISION_POINTS = 10
_METHOD_DEFINITION_RE = re.compile(
    r"""
    ^[ \t]*
    (?:[A-Za-z_][A-Za-z0-9_:<>,~*&\[\] ]*[ \t]+)?
    (?P<name>(?:(?:[A-Za-z_][A-Za-z0-9_]*::)+)?~?[A-Za-z_][A-Za-z0-9_]*)
    \s*\((?P<params>[^;{}]*)\)
    \s*(?P<cv>(?:(?:const|volatile)\s*)*)(?P<ref>&&?)?\s*
    (?:noexcept(?:\s*\([^)]*\))?\s*)?(?:override\s*)?(?:final\s*)?
    \{
    """,
    re.MULTILINE | re.VERBOSE,
)
_METHOD_DECISION_RE = re.compile(
    r"\b(?:if|for|while|catch)\s*\(|\bcase\b|&&|\|\||(?<!\?)\?(?!\?)"
)
_NON_FUNCTION_DEFINITION_NAMES = {"if", "for", "while", "switch", "catch"}


class _Scope(NamedTuple):
    """A class or namespace definition and the offsets its body spans."""

    start: int
    opening_brace: int
    body_end: int
    kind: str
    name: str


@functools.lru_cache(maxsize=2)
def _brace_pairs(stripped: str) -> Dict[int, int]:
    """Map each opening brace to its closing brace, or to the end of the source."""
    pairs: Dict[int, int] = {}
    unclosed: List[int] = []
    for match in re.finditer(r"[{}]", stripped):
        if match.group() == "{":
            unclosed.append(match.start())
        elif unclosed:
            pairs[unclosed.pop()] = match.start()
    pairs.update(dict.fromkeys(unclosed, len(stripped)))
    return pairs


@functools.lru_cache(maxsize=2)
def _scopes(stripped: str) -> List[_Scope]:
    """Return every class and namespace definition ordered by its source position."""
    scopes = []
    for match in _SCOPE_DEFINITION_RE.finditer(stripped):
        opening_brace = match.end() - 1
        class_name = match.group("class")
        name = class_name or match.group("namespace")
        kind = "class" if class_name else "namespace"
        body_end = _method_body_end(stripped, opening_brace)
        # An unnamed namespace has one identity per enclosing namespace in a translation unit.
        scopes.append(_Scope(match.start(), opening_brace, body_end, kind, name or "<anonymous>"))
    return scopes


def _enclosing_scopes(stripped: str, match: re.Match) -> list[tuple[int, str, str]]:
    """Return containing namespace/class scopes ordered by their source position."""
    return [
        (scope.start, scope.kind, scope.name)
        for scope in _scopes(stripped)
        if scope.opening_brace < match.start() < scope.body_end
    ]


def _method_definitions(stripped: str):
    """Yield methods and explicitly typed free-function definitions."""
    for match in _METHOD_DEFINITION_RE.finditer(stripped):
        name = match.group("name")
        if name in _NON_FUNCTION_DEFINITION_NAMES:
            continue
        has_return_type = bool(stripped[match.start():match.start("name")].strip())
        if "::" not in name and not has_return_type and not any(
            kind == "class" for _, kind, _ in _enclosing_scopes(stripped, match)
        ):
            continue
        yield match


def _method_body_end(stripped: str, opening_brace: int) -> int:
    """Return the matching closing brace offset, or the end of the source."""
    return _brace_pairs(stripped)[opening_brace]


def _method_signature(match: re.Match) -> str:
    """Return a stable-enough signature key that distinguishes method overloads."""
    params = re.sub(r"\s+", " ", match.group("params").strip())
    cv_qualifiers = " ".join(match.group("cv").split())
    ref_qualifier = match.group("ref") or ""
    suffix = " ".join(part for part in (cv_qualifiers, ref_qualifier) if part)
    return f"{match.group('name')}({params})" + (f" {suffix}" if suffix else "")


_SCOPE_DEFINITION_RE = re.compile(
    r"\b(?:(?:class|struct)\s+(?P<class>[A-Za-z_][A-Za-z0-9_]*)[^;{}]*|"
    r"namespace(?:\s+(?P<namespace>[A-Za-z_][A-Za-z0-9_:]*))?\s*)\{"
)


def _qualified_method_signature(stripped: str, match: re.Match) -> str:
    """Return a signature qualified by its enclosing inline class when needed."""
    signature = _method_signature(match)
    if "::" in match.group("name"):
        return signature
    enclosing = _enclosing_scopes(stripped, match)
    if not enclosing:
        return signature
    scope = "::".join(name for _, _, name in enclosing)
    return f"{scope}::{signature}"


def _method_complexities(stripped: str) -> Dict[str, int]:
    """Return decision-point counts for supported function and method definitions."""
    result: Dict[str, int] = {}
    for match in _method_definitions(stripped):
        opening_brace = stripped.find("{", match.start(), match.end())
        body_end = _method_body_end(stripped, opening_brace)
        decision_points = len(_METHOD_DECISION_RE.findall(stripped[opening_brace:body_end]))
        signature = _qualified_method_signature(stripped, match)
        result[signature] = max(result.get(signature, 0), decision_points)
    return result


_ROLE_SUFFIXES = ("_tests", "_test", "_fuzzer", "_fuzz", "_benchmarks", "_benchmark", "_bench")
_IDENTIFIER_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


def _strip_role_suffix(stem: str) -> Tuple[str, str]:
    """Split a known trailing file-role suffix such as `_tests` from a file stem."""
    for suffix in _ROLE_SUFFIXES:
        if stem.endswith(suffix):
            return stem[: -len(suffix)], suffix
    return stem, ""


def _renamed_identifier(old_path: str, new_path: str) -> Tuple[str, str] | None:
    """Return the (old, new) identifier implied by a file rename, such as Foo.cc -> Bar.cc.

    Matching file-role suffixes (`_tests`, `_fuzzer`, etc.) are stripped so
    `FooFilter_tests.cc` -> `BarFilter_tests.cc` implies `FooFilter` -> `BarFilter`.
    """
    old_base, old_role = _strip_role_suffix(Path(old_path).stem)
    new_base, new_role = _strip_role_suffix(Path(new_path).stem)
    if old_role != new_role or old_base == new_base:
        return None
    if not all(_IDENTIFIER_RE.fullmatch(name) for name in (old_base, new_base)):
        return None
    return old_base, new_base


def _renamed_complexities(
    complexities: Dict[str, int], renamed_identifier: Tuple[str, str] | None
) -> Dict[str, int]:
    """Add baseline keys with a renamed file's class name replaced by its new name."""
    if renamed_identifier is None:
        return complexities
    old_name, new_name = renamed_identifier
    old_name_re = re.compile(rf"\b{re.escape(old_name)}(?=$|[^A-Za-z0-9_]|Tests?\b)")
    result = dict(complexities)
    for signature, decision_points in complexities.items():
        renamed = old_name_re.sub(new_name, signature)
        result[renamed] = max(result.get(renamed, 0), decision_points)
    return result


def _check_method_complexity(
    stripped: str,
    baseline_stripped: str | None = None,
    baseline_renamed_identifier: Tuple[str, str] | None = None,
) -> List[Tuple[int, str, str]]:
    """Flag supported C++ definitions with too many decision points.

    `baseline_renamed_identifier` is the (old, new) class name implied when the baseline came from
    a file this one was renamed from; baseline definitions then also match under the new name.
    """
    baseline = (
        _renamed_complexities(_method_complexities(baseline_stripped), baseline_renamed_identifier)
        if baseline_stripped is not None
        else {}
    )
    errors: List[Tuple[int, str, str]] = []
    for match in _method_definitions(stripped):
        opening_brace = stripped.find("{", match.start(), match.end())
        body_end = _method_body_end(stripped, opening_brace)
        decision_points = len(_METHOD_DECISION_RE.findall(stripped[opening_brace:body_end]))
        baseline_decision_points = baseline.get(_qualified_method_signature(stripped, match), 0)
        if decision_points <= max(_MAX_METHOD_DECISION_POINTS, baseline_decision_points):
            continue
        line = stripped.count("\n", 0, match.start("name")) + 1
        errors.append(
            (
                line,
                (
                    f"complex method ({decision_points} decision points; "
                    f"limit {_MAX_METHOD_DECISION_POINTS})"
                ),
                (
                    f"Extract focused helpers until `{match.group('name')}` has at most "
                    f"{_MAX_METHOD_DECISION_POINTS} decision points. This mirrors the external "
                    "Complex Method gate in the local lint command."
                ),
            )
        )
    return errors


def _looks_like_parameter_list(params: str) -> bool:
    """Return true if `params` looks like C++ parameter declarations, not ctor arguments."""
    params = params.strip()
    if not params:
        return True
    if any(token in params for token in ('"', "'", "(", ")")):
        return False

    # Function signatures contain parameter types. Local direct-initialization false positives
    # usually contain literals, variable names, or function calls instead.
    return bool(
        re.search(
            r"\b(?:const|std::|donner::|xml::|svg::|RcString|XMLQualifiedName|"
            r"XMLQualifiedNameRef|RcStringOrRef|string_view|size_t|int|bool|char|auto)\b|[&*]",
            params,
        )
    )


def _check_ref_return_types(
    stripped: str, raw_lines: List[str], posix_path: str
) -> List[Tuple[int, str, str]]:
    if any(prefix in posix_path for prefix in _REF_RETURN_EXEMPT_PATHS):
        return []

    errors: List[Tuple[int, str, str]] = []
    for m in _REF_RETURN_RE.finditer(stripped):
        if not _looks_like_parameter_list(m.group("params")):
            continue

        line = stripped.count("\n", 0, m.start()) + 1
        if _is_suppressed(raw_lines, line):
            continue

        errors.append(
            (
                line,
                f"`{m.group('type').strip()}` return type",
                (
                    "Return an owning value such as XMLQualifiedName or RcString instead. "
                    "`*Ref` types are for input parameters; returning them makes it easy to "
                    "bind a view to storage owned by a temporary."
                ),
            )
        )

    return errors


_C_LIKE_LITERAL = r"\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'"
# A search-style call and its argument list, allowing one level of nested parentheses.
_XML_SCAN_CALL_RE = re.compile(
    r"(?<![\w])(?P<call>find|rfind|find_first_of|find_last_of|starts_with|ends_with|compare|"
    r"contains|StartsWith|EndsWith|Contains|Find)\s*\("
    r"(?P<args>(?:" + _C_LIKE_LITERAL + r"|\((?:" + _C_LIKE_LITERAL + r"|[^;()\"'])*\)|[^;()\"'])*)"
    r"\)"
)
# Tokenizes an argument list so only top-level literal arguments are examined.
_XML_SCAN_ARGUMENT_TOKEN_RE = re.compile(
    r"(?P<literal>" + _C_LIKE_LITERAL + r")|\((?:" + _C_LIKE_LITERAL + r"|[^;()\"'])*\)|.",
    re.DOTALL,
)
# A bare `<`, or `<` opening a tag, end tag, comment, CDATA section or processing instruction.
# Operator text such as "<=", "<<" or "<>" is not markup.
_XML_MARKUP_LITERAL_RE = re.compile(r"<|<[A-Za-z_:/!?].*|>|/>|-->|\]\]>|\?>|url\(#.*", re.DOTALL)
# A literal wrapped in a string constructor, `find(std::string_view("</"))`, is still the argument.
_XML_SCAN_WRAPPED_LITERAL_RE = re.compile(
    r"(?<![\w:])(?:std::)?(?:string_view|string|RcString)\s*\(\s*(?P<literal>"
    + _C_LIKE_LITERAL
    + r")\s*\)"
)
_XML_SCAN_DESCRIPTION = "hand-rolled XML markup scan"
_XML_SCAN_REMEDIATION = (
    "Derive markup boundaries from the parse or token stream you already have: XMLNode location "
    "accessors, attribute source locations, XMLParser::GetAttributeLocation, or xml::Tokenize for "
    "tolerant cursor, highlight, and source-bounds work. A named exception carries "
    "`// NOLINT(banned_patterns: xml-scan <exception>)`; see AGENTS.md."
)
# Exception names accepted by the xml-scan suppression marker (see AGENTS.md).
_XML_SCAN_EXCEPTIONS = (
    "xml-parser",
    "xml-tokenizer",
    "xml-writer",
    "dirty-range-fallback",
    "syntax-highlight",
    "css-tokenizer",
    "test-literal",
)
_XML_SCAN_SUPPRESSION_RE = re.compile(
    r"//\s*NOLINT\(banned_patterns:\s*xml-scan\s+(?P<exception>[a-z-]+)\b[^)]*\)"
)
# The strict parser, the error-recovery tokenizer and the CSS tokenizer are the scanners.
_XML_SCAN_EXEMPT_PATHS = (
    "donner/base/xml/XMLParser.cc",
    "donner/base/xml/XMLTokenizer.h",
    "donner/css/parser/details/Tokenizer.cc",
)
_TEST_PATH_RE = re.compile(
    r"(?:^|/)(?:tests?|testing)/|_tests?\.[a-z]+$|_fuzzer\.[a-z]+$"
)
# Preexisting sites, capped per file. The cap must equal the file's current count: growth fails, and
# so does a stale cap after a site is removed, so the list only ratchets down.
_XML_SCAN_ALLOWLIST: Dict[str, int] = {
    "donner/benchmarks/StructuredEditingPerfBench.cpp": 1,
    "donner/editor/DocumentSyncController.cc": 2,
    "donner/editor/FocusView.cc": 2,
    "donner/editor/FontPreviewCache.cc": 3,
    "donner/editor/SidebarPresenter.cc": 1,
    "donner/editor/XmlAutocomplete.cc": 1,
    "tools/svg_suite/Provenance.cc": 3,
}


class _SiteCaps(NamedTuple):
    """Preexisting sites of one rule, capped per file by a module-level allowlist."""

    allowlist_name: str
    allowlist: Dict[str, int]
    description: str
    remediation: str
    # What a site in the allowlist is, for the message about a cap that is now too high.
    site_kind: str


_XML_SCAN_CAPS = _SiteCaps(
    "_XML_SCAN_ALLOWLIST",
    _XML_SCAN_ALLOWLIST,
    _XML_SCAN_DESCRIPTION,
    _XML_SCAN_REMEDIATION,
    "A grandfathered site",
)


def _check_site_cap(caps: _SiteCaps, hits: List[int], allowed: int) -> List[Tuple[int, str, str]]:
    """Return an error for every line in `hits` above the cap, or one for a cap above the count."""
    if len(hits) == allowed:
        return []
    detail = f" ({len(hits)} sites, allowlist cap {allowed})" if allowed else ""
    if len(hits) > allowed:
        return [(line, caps.description + detail, caps.remediation) for line in hits]
    action = "remove this file's entry" if not hits else f"lower this file's cap to {len(hits)}"
    return [
        (
            1,
            f"stale {caps.description} allowlist cap{detail}",
            f"{caps.site_kind} was removed: {action} in {caps.allowlist_name} in "
            "build_defs/check_banned_patterns.py so the cap cannot be reused.",
        )
    ]


def _strip_comments_keep_literals(text: str) -> Tuple[str, List[Tuple[int, int]]]:
    """Blank out C++ comments with spaces, keeping literals, offsets and line numbers intact.

    Returns the text and the [start, end) offsets of its string and character literals.
    """
    literals: List[Tuple[int, int]] = []

    def replace(lexeme: re.Match) -> str:
        if lexeme.group("comment") is not None:
            return re.sub(r"[^\n]", " ", lexeme.group(0))
        literals.append(lexeme.span())
        return lexeme.group(0)

    return _CPP_LEXEME_RE.sub(replace, text), literals


def _xml_scan_suppressed(raw_lines: List[str], line: int) -> bool:
    markers = (
        _XML_SCAN_SUPPRESSION_RE.search(raw_lines[idx])
        for idx in range(line - 1, min(line + 2, len(raw_lines)))
    )
    return any(marker and marker.group("exception") in _XML_SCAN_EXCEPTIONS for marker in markers)


def _markup_scan_lines(text: str, literal_spans: List[Tuple[int, int]]) -> List[int]:
    """Return the line of every search call outside a literal whose top-level argument is markup."""
    literal_starts = [start for start, _ in literal_spans]
    lines: List[int] = []
    position = 0
    while call := _XML_SCAN_CALL_RE.search(text, position):
        # Resume just past the call name so a nested call in its arguments is also examined.
        position = call.start("call") + 1
        enclosing = bisect.bisect_right(literal_starts, call.start()) - 1
        inside_literal = enclosing >= 0 and call.start() < literal_spans[enclosing][1]
        literals = (
            token.group("literal")[1:-1]
            for token in _XML_SCAN_ARGUMENT_TOKEN_RE.finditer(
                _XML_SCAN_WRAPPED_LITERAL_RE.sub(r"\g<literal>", call.group("args"))
            )
            if token.group("literal")
        )
        if not inside_literal and any(_XML_MARKUP_LITERAL_RE.fullmatch(arg) for arg in literals):
            lines.append(text.count("\n", 0, call.start()) + 1)
    return lines


def _check_xml_scanning(
    raw: str, raw_lines: List[str], posix_path: str
) -> List[Tuple[int, str, str]]:
    """Flag search calls over raw markup in non-test C++, beyond the file's allowlisted count."""
    exempt_paths = (posix_path.endswith(path) for path in _XML_SCAN_EXEMPT_PATHS)
    if _TEST_PATH_RE.search(posix_path) or any(exempt_paths):
        return []

    hits = [
        line
        for line in _markup_scan_lines(*_strip_comments_keep_literals(raw))
        if not _xml_scan_suppressed(raw_lines, line)
    ]
    allowed = next(
        (count for path, count in _XML_SCAN_ALLOWLIST.items() if posix_path.endswith(path)), 0
    )
    return _check_site_cap(_XML_SCAN_CAPS, hits, allowed)


def _resolve_exact_path(root: Path, path: str) -> Path | None:
    """Return `path` under `root` if it exists with every component spelled as on disk."""
    resolved = root
    for component in path.split("/"):
        if not resolved.is_dir() or component not in os.listdir(resolved):
            return None
        resolved = resolved / component
    return resolved


def _listed_path_problem(root: Path, path: str) -> str | None:
    if "\\" in path or path.startswith("/") or path != posixpath.normpath(path):
        return "is not a normalized repository-relative path; write it as `dir/File.cc`"
    resolved = _resolve_exact_path(root, path)
    if resolved is None or not resolved.is_file():
        return "does not exist; remove the entry or move it to the new path"
    return None


def _invalid_site_cap_entries(
    root: Path, caps: _SiteCaps, exempt_name: str = "", exempt_paths: Tuple[str, ...] = ()
) -> List[str]:
    """Describe allowlist and exemption entries that cannot match a file under `root`."""
    problems = [
        f"{path}: {caps.allowlist_name} cap {cap}; remove the entry, a cap must be positive"
        for path, cap in caps.allowlist.items()
        if cap <= 0
    ]
    for name, paths in ((caps.allowlist_name, caps.allowlist), (exempt_name, exempt_paths)):
        problems.extend(
            f"{path}: listed in {name} but {problem}"
            for path in paths
            if (problem := _listed_path_problem(root, path))
        )
    return problems


def _invalid_xml_scan_list_entries(root: Path) -> List[str]:
    return _invalid_site_cap_entries(
        root, _XML_SCAN_CAPS, "_XML_SCAN_EXEMPT_PATHS", _XML_SCAN_EXEMPT_PATHS
    )


_GPU_READBACK_SCOPE_RE = re.compile(r"(?:^|/)(?:donner/svg|donner/editor)/")
_GPU_READBACK_EXCLUDED_PATH_RE = re.compile(
    r"(?:^|/)(?:tests|fuzz|repro|benchmarks|tool)/|_tests?\.[a-z]+$"
)
_GPU_READBACK_CALL_RE = re.compile(r"(?:\.|->)\s*takeSnapshot(?:Interruptibly)?\s*\(")
_GPU_READBACK_DESCRIPTION = "unreviewed GPU readback call"
_GPU_READBACK_REMEDIATION = (
    "Keep ordinary rendering, retained tiles, composition, and presentation GPU resident using "
    "takeTextureSnapshot() instead of takeSnapshot()/takeSnapshotInterruptibly(). If a bounded "
    "CPU consumer explicitly requires pixel readback, add or update its audited entry and cap in "
    "_GPU_READBACK_ALLOWLIST in build_defs/check_banned_patterns.py with a concise justification."
)
# Audited production readback sites, capped per file. The cap must equal the file's current count:
# growth fails, and a stale cap after a site is removed fails so the list only ratchets down.
_GPU_READBACK_ALLOWLIST: Dict[str, int] = {
    # Non-texture-compositing icon raster fallback and explicit atlas CPU bitmap materialization.
    "donner/editor/EmbeddedSvgIcon.cc": 3,
    # Explicit interruptible CPU thumbnail capture (including test readback) and planned snapshot.
    "donner/editor/RenderWorker.cc": 3,
    # One-shot rotate cursor rasterization into straight-alpha RGBA cursor bytes.
    "donner/editor/RotateCursorSet.cc": 1,
    # Synchronous RenderSession snapshot into its CPU output bitmap.
    "donner/editor/app/EditorApp.cc": 1,
    # Diagnostic pixel-identity verification snapshot capture.
    "donner/svg/compositor/CompositorController.cc": 1,
    # Lazy CompositorLayer::bitmap() readback accessor for explicit CPU consumers.
    "donner/svg/compositor/CompositorLayer.h": 1,
    # Non-texture-compositing backend fallback for OpenType SVG glyph images.
    "donner/svg/renderer/OpenTypeSvgGlyphRenderer.cc": 1,
    # Thumbnail/atlas non-texture fallbacks and Renderer::takeSnapshot[Interruptibly] forwarding.
    "donner/svg/renderer/Renderer.cc": 4,
    # RendererDriver::takeSnapshot() forwarding.
    "donner/svg/renderer/RendererDriver.cc": 1,
    # Non-texture-compositing backend fallback for prepared filter images.
    "donner/svg/renderer/RendererDriverFilters.cc": 1,
    # Lazy RendererImage::bitmap() readback accessor for explicit CPU consumers.
    "donner/svg/renderer/RendererImage.h": 1,
    # Explicit C-ABI RGBA pixel buffer export for JS callers (donner_render_svg).
    "donner/svg/renderer/wasm/wasm_bridge.cc": 1,
    # Explicit C-ABI Geode RGBA pixel buffer export for JS callers.
    "donner/svg/renderer/wasm/wasm_bridge_geode.cc": 1,
}


_GPU_READBACK_CAPS = _SiteCaps(
    "_GPU_READBACK_ALLOWLIST",
    _GPU_READBACK_ALLOWLIST,
    _GPU_READBACK_DESCRIPTION,
    _GPU_READBACK_REMEDIATION,
    "An audited readback site",
)


def _check_gpu_readbacks(stripped: str, posix_path: str) -> List[Tuple[int, str, str]]:
    """Flag unreviewed takeSnapshot[Interruptibly] member calls beyond a file's allowlist cap."""
    scope = _GPU_READBACK_SCOPE_RE.search(posix_path)
    if scope is None or _GPU_READBACK_EXCLUDED_PATH_RE.search(posix_path[scope.start():]):
        return []

    hits = [
        stripped.count("\n", 0, match.start()) + 1
        for match in _GPU_READBACK_CALL_RE.finditer(stripped)
    ]
    relative_path = posix_path[scope.start():].lstrip("/")
    allowed = _GPU_READBACK_ALLOWLIST.get(relative_path, 0)
    return _check_site_cap(_GPU_READBACK_CAPS, hits, allowed)


def _invalid_gpu_readback_list_entries(root: Path) -> List[str]:
    return _invalid_site_cap_entries(root, _GPU_READBACK_CAPS)


# A `//` or `/* */` comment, with the code beside it on its first and last lines.
class _Comment(NamedTuple):
    start: int
    line: int
    column: int
    text: str
    code_before: str
    code_after: str


class _CommentBlock(NamedTuple):
    """Comment text that reads as one unit: adjacent `//` lines, or one `/* */` comment."""

    start: int
    # (line number, text without comment markers), without blank lines at the start.
    lines: Tuple[Tuple[int, str], ...]
    is_doxygen: bool
    is_exempt: bool

    @property
    def line(self) -> int:
        return self.lines[0][0]

    @property
    def text(self) -> str:
        """The whitespace-normalized text, which rewrapping and moving do not change."""
        return _joined_text(self.lines)


# `////` and `/***` are ordinary comments to Doxygen, and `/**/` is an empty one.
_DOXYGEN_COMMENT_RE = re.compile(r"///(?!/)|//!|/\*\*(?![*/])|/\*!")
_COMMENT_OPENER_RE = re.compile(r"/{2,}!?<?|/\*+!?<?")
_COMMENT_LINE_LEADER_RE = re.compile(r"\s*\*(?=\s|$)")
# Comments that a tool reads. Text after the directive is its reason, which can wrap.
_COMMENT_DIRECTIVE_RE = re.compile(
    r"(?:NOLINT(?:NEXTLINE|BEGIN|END)?(?!\w)(?:\([^)]*\))?|clang-format\s+(?:on|off)\b"
    r"|IWYU\b(?:\s+pragma:\s*\w+)?|LCOV_EXCL_\w+)\s*(?P<reason>.*)",
    re.DOTALL,
)
_ARGUMENT_NAME_RE = re.compile(r"\w+\s*=")
_SCOPE_CLOSER_CODE_RE = re.compile(r"\}[\s;),]*")
_SCOPE_CLOSER_TEXT_RE = re.compile(
    r"(?:end\s+)?(?:anonymous\s+)?namespace(?:\s+[\w:]+)?|extern\s+\"C\"|"
    r"(?:end\s+)?(?:class|struct|union|enum(?:\s+class)?)\s+[\w:]+"
)
_CONDITIONAL_CLOSER_CODE_RE = re.compile(r"#\s*(?:else|endif)")
# A preprocessor condition: words joined by operators, where prose has adjacent words.
_CONDITIONAL_CLOSER_TEXT_RE = re.compile(r"(?!.*\w\s+\w)[\w!()<>=&|,\s]+")
_FILE_HEADER_RE = re.compile(
    r"\bcopyright\b|\bSPDX-License-Identifier\b|\blicensed under\b|@generated\b|"
    r"\bauto-?generated\b|\bgenerated by\b",
    re.IGNORECASE,
)

_COMMENT_PREFIX_RE = re.compile(r"(?P<prefix>SPEC|INVARIANT|WORKAROUND|ADR):\s*(?P<body>.*)")
_ADR_POINTER_RE = re.compile(
    r"ADR: (?P<path>docs/design_docs/\d{4}(?:-\d+)?-[A-Za-z][A-Za-z0-9_-]*\.md)"
)
_COMMENT_LINK_RE = re.compile(
    # An issue or pull request number, or a URL.
    r"(?<!\w)(?:[\w.-]+/[\w.-]+)?#[1-9]\d*\b|https?://\S+"
    # A test file or target, `SuiteTests.Case`, or `test Suite.Case`.
    r"|\b\w+_tests?\b|\b[A-Z]\w*Tests?\.[A-Z]\w+|\b[Tt]est [A-Z]\w+\.[A-Z]\w+"
)
_REMOVAL_CONDITION_RE = re.compile(r"(?<!\bnot )(?<!\bnever )\bremove\b", re.IGNORECASE)
_TODO_MARKER_RE = re.compile(
    r"(?:(?:TODO|FIXME|HACK)(?:\([^)]*\))?|[@\\]todo)(?=[:,.;!\s]|$)"
)

_COMMENT_POLICY_REMEDIATION = (
    "Delete the comment if the code already says it. Otherwise start it with `SPEC:` (a "
    "standard's requirement, with the section), `INVARIANT:` (what must hold, and what breaks if "
    "it does not), `WORKAROUND:` (an issue, URL or test link, and when to remove it) or `ADR:` "
    "(only the path of a docs/design_docs/ page). API documentation uses `///`. See AGENTS.md "
    "\"Coding Style\"."
)
_UNLINKED_TODO_DESCRIPTION = "TODO/FIXME/HACK without an issue link and a removal condition"
_UNLINKED_TODO_REMEDIATION = (
    "Fix it now, or file an issue and write `// WORKAROUND: <constraint>. See #1234; remove when "
    "<condition>.` A linked `TODO: ... #1234 ... remove when <condition>` also passes."
)
# Preexisting unlinked markers, capped per file like _XML_SCAN_ALLOWLIST: the list only shrinks.
_UNLINKED_TODO_ALLOWLIST: Dict[str, int] = {
    "donner/base/xml/tests/XMLNode_tests.cc": 1,
    "donner/base/xml/tests/XMLParser_tests.cc": 1,
    "donner/css/parser/tests/SelectorParser_tests.cc": 1,
    "donner/editor/TextEditor.cc": 3,
    "donner/editor/TextEditor.h": 1,
    "donner/svg/SVGTextContentElement.cc": 1,
    "donner/svg/components/layout/LayoutSystem.cc": 4,
    "donner/svg/components/shadow/ComputedShadowTreeComponent.h": 1,
    "donner/svg/components/shadow/ShadowTreeSystem.cc": 1,
    "donner/svg/components/text/TextSystem.cc": 1,
    "donner/svg/core/tests/Path_tests.cc": 4,
    "donner/svg/parser/tests/PointsListParser_tests.cc": 1,
    "donner/svg/parser/tests/SVGParser_tests.cc": 3,
    "donner/svg/properties/PropertyRegistry.cc": 1,
    "donner/svg/tests/SVGFilterElement_tests.cc": 2,
    "donner/svg/tests/SVGPatternElement_tests.cc": 2,
}
_UNLINKED_TODO_CAPS = _SiteCaps(
    "_UNLINKED_TODO_ALLOWLIST",
    _UNLINKED_TODO_ALLOWLIST,
    _UNLINKED_TODO_DESCRIPTION,
    _UNLINKED_TODO_REMEDIATION,
    "A grandfathered site",
)
# Files (`dir/File.cc`) and directories (`dir/`) with no unclassified comment left. Every scan keeps
# them that way, with or without a baseline. Add a path once its comments are cleaned up. An entry
# covers the test files under it only if the entry is itself a test path, such as `dir/tests/`.
_CLASSIFIED_COMMENT_PATHS: Tuple[str, ...] = (
    "donner/base/element/",
    "donner/base/encoding/",
    "donner/base/fonts/",
    "donner/base/parser/",
    "donner/base/tasks/",
    "donner/css/",
    "donner/svg/components/filter/",
    "donner/svg/graph/",
    "donner/svg/renderer/benchmarks/",
    "donner/svg/renderer/wasm/",
)


def _joined_text(lines: Tuple[Tuple[int, str], ...]) -> str:
    return " ".join(" ".join(text for _, text in lines).split())


def _comment_text_lines(comment: _Comment) -> List[Tuple[int, str]]:
    """Split a comment into (line number, text), without its markers."""
    is_block = comment.text.startswith("/*")
    body = comment.text.removesuffix("*/") if is_block else comment.text
    lines = _COMMENT_OPENER_RE.sub("", body, count=1).split("\n")
    if is_block:
        lines[1:] = [_COMMENT_LINE_LEADER_RE.sub("", line, count=1) for line in lines[1:]]
    # A trailing backslash continues a `//` comment; a leading one starts a Doxygen command.
    return [
        (comment.line + index, line.rstrip(" \t\\").lstrip()) for index, line in enumerate(lines)
    ]


def _comments(raw: str, lexemes: List[Tuple[int, str]]) -> List[_Comment]:
    line_starts = [0] + [match.end() for match in re.finditer("\n", raw)]
    result: List[_Comment] = []
    for start, text in lexemes:
        end = start + len(text)
        line = bisect.bisect_right(line_starts, start)
        line_start = line_starts[line - 1]
        line_end = raw.find("\n", end)
        result.append(
            _Comment(
                start=start,
                line=line,
                column=start - line_start,
                text=text,
                code_before=raw[line_start:start].strip(),
                code_after=raw[end : None if line_end < 0 else line_end].strip(" \t\\"),
            )
        )
    return result


def _is_doxygen(comment: _Comment) -> bool:
    return _DOXYGEN_COMMENT_RE.match(comment.text) is not None


def _directive(comment: _Comment) -> re.Match | None:
    if _is_doxygen(comment):
        return None
    return _COMMENT_DIRECTIVE_RE.match(_joined_text(tuple(_comment_text_lines(comment))))


def _continues_comment(group: List[_Comment], comment: _Comment) -> bool:
    """Return true if `comment` is the next line of the `//` comment in `group`."""
    first, last = group[0], group[-1]
    if comment.code_before or not all(c.text.startswith("//") for c in (last, comment)):
        return False
    if comment.line != last.line + last.text.count("\n") + 1:
        return False
    if _is_doxygen(first) != _is_doxygen(comment) or _directive(comment):
        return False
    # The line after a trailing comment continues it only when it is aligned with it.
    if first.code_before and comment.column != first.column:
        return False
    directive = _directive(first)
    return directive is None or bool(directive.group("reason"))


def _is_scope_closer(comment: _Comment, text: str) -> bool:
    if _SCOPE_CLOSER_CODE_RE.fullmatch(comment.code_before):
        return _SCOPE_CLOSER_TEXT_RE.fullmatch(text) is not None
    if _CONDITIONAL_CLOSER_CODE_RE.fullmatch(comment.code_before):
        return _CONDITIONAL_CLOSER_TEXT_RE.fullmatch(text) is not None
    return False


def _is_argument_comment(comment: _Comment, text: str) -> bool:
    """Match a one-line `/* */` before code: `/*param=*/`, `/*unused*/` or `/* implicit */`."""
    if not comment.text.startswith("/*") or "\n" in comment.text:
        return False
    return bool(comment.code_after) or _ARGUMENT_NAME_RE.fullmatch(text) is not None


def _is_file_header(raw: str, comment: _Comment, text: str) -> bool:
    """Match a license or generated-code notice above the first declaration of the file."""
    if comment.code_before or not _FILE_HEADER_RE.search(text):
        return False
    code_above = _strip_comments_and_strings(raw).split("\n")[: comment.line - 1]
    return all(not line.strip() or line.lstrip().startswith("#") for line in code_above)


def _comment_block(raw: str, group: List[_Comment]) -> _CommentBlock:
    lines = [line for comment in group for line in _comment_text_lines(comment)]
    while len(lines) > 1 and not lines[0][1]:
        del lines[0]
    first = group[0]
    text = _joined_text(tuple(lines))
    is_exempt = (
        _is_doxygen(first)
        # A bare `//` keeps clang-format from joining lines.
        or not text
        or _directive(first) is not None
        or _is_argument_comment(first, text)
        or _is_scope_closer(first, text)
        or _is_file_header(raw, first, text)
    )
    return _CommentBlock(first.start, tuple(lines), _is_doxygen(first), is_exempt)


def _comment_blocks(raw: str, lexemes: List[Tuple[int, str]]) -> List[_CommentBlock]:
    groups: List[List[_Comment]] = []
    for comment in _comments(raw, lexemes):
        if groups and _continues_comment(groups[-1], comment):
            groups[-1].append(comment)
        else:
            groups.append([comment])
    return [_comment_block(raw, group) for group in groups]


def _has_link_and_removal_condition(text: str) -> bool:
    return bool(_COMMENT_LINK_RE.search(text) and _REMOVAL_CONDITION_RE.search(text))


def _todo_markers(block: _CommentBlock) -> List[Tuple[int, bool]]:
    """Return the (line, is linked) of every marker; its text ends at a blank line or marker."""
    result: List[Tuple[int, bool]] = []
    for index, (line, text) in enumerate(block.lines):
        if not _TODO_MARKER_RE.match(text):
            continue
        end = index + 1
        while end < len(block.lines) and block.lines[end][1]:
            if _TODO_MARKER_RE.match(block.lines[end][1]):
                break
            end += 1
        linked = _has_link_and_removal_condition(_joined_text(block.lines[index:end]))
        result.append((line, linked))
    return result


def _comment_prefix(block: _CommentBlock) -> re.Match | None:
    return None if block.is_doxygen else _COMMENT_PREFIX_RE.fullmatch(block.text)


def _adr_pointer(block: _CommentBlock) -> re.Match | None:
    if block.is_doxygen or len(block.lines) != 1:
        return None
    return _ADR_POINTER_RE.fullmatch(block.text)


def _prefix_problem(block: _CommentBlock, prefix: str, body: str) -> str | None:
    """Describe what a prefixed comment lacks."""
    if prefix == "ADR":
        pointer = _adr_pointer(block)
        if pointer is None:
            return "`ADR:` is not a one-line `ADR: docs/design_docs/NNNN-name.md` pointer"
        target = _resolve_exact_path(Path.cwd(), pointer.group("path"))
        if target is None or not target.is_file():
            return f"`ADR:` names a missing file (`{pointer.group('path')}`)"
        return None
    if not body:
        return f"`{prefix}:` comment without a body"
    if prefix == "WORKAROUND" and not _has_link_and_removal_condition(body):
        return "`WORKAROUND:` without a link (#1234, a URL or a test name) and a `remove` condition"
    return None


def _is_unclassified(block: _CommentBlock) -> bool:
    if block.is_exempt or _comment_prefix(block):
        return False
    markers = _todo_markers(block)
    return not (markers and markers[0] == (block.line, True))


def _new_comment_blocks(
    blocks: List[_CommentBlock], baseline_blocks: List[_CommentBlock]
) -> List[_CommentBlock]:
    """Return the blocks whose text occurs more often than in the baseline."""
    remaining = Counter(block.text for block in baseline_blocks)
    result: List[_CommentBlock] = []
    for block in blocks:
        if remaining[block.text] > 0:
            remaining[block.text] -= 1
        else:
            result.append(block)
    return result


def _is_classified_path(posix_path: str) -> bool:
    is_test = _TEST_PATH_RE.search(posix_path)
    return any(
        ("/" + path in "/" + posix_path if path.endswith("/") else
         ("/" + posix_path).endswith("/" + path))
        and (not is_test or _TEST_PATH_RE.search(path))
        for path in _CLASSIFIED_COMMENT_PATHS
    )


def _unclassified_comment_errors(
    blocks: List[_CommentBlock], posix_path: str, baseline: str | None
) -> List[Tuple[int, str, str]]:
    unclassified = [block for block in blocks if _is_unclassified(block)]
    if _is_classified_path(posix_path):
        description = "unclassified comment in a path that allows none"
    elif baseline is not None and not _TEST_PATH_RE.search(posix_path):
        description = "new or edited comment without a SPEC:/INVARIANT:/WORKAROUND:/ADR: prefix"
        baseline_blocks = _comment_blocks(baseline, _comment_lexemes(baseline, ".cc"))
        unclassified = _new_comment_blocks(
            unclassified, [block for block in baseline_blocks if _is_unclassified(block)]
        )
    else:
        return []
    return [(block.line, description, _COMMENT_POLICY_REMEDIATION) for block in unclassified]


def _check_comment_policy(
    blocks: List[_CommentBlock], raw_lines: List[str], posix_path: str, baseline: str | None
) -> List[Tuple[int, str, str]]:
    """Check comment prefixes, TODO markers, and unclassified comments.

    `baseline` is the file's earlier source, empty for a new file. None disables the check for new
    unclassified comments.
    """
    errors = [
        (block.line, problem, _COMMENT_POLICY_REMEDIATION)
        for block in blocks
        if (prefix := _comment_prefix(block))
        and (problem := _prefix_problem(block, prefix.group("prefix"), prefix.group("body")))
    ]
    errors.extend(_unclassified_comment_errors(blocks, posix_path, baseline))
    errors = [error for error in errors if not _is_suppressed(raw_lines, error[0])]

    unlinked = [
        line
        for block in blocks
        for line, linked in _todo_markers(block)
        if not linked and not _is_suppressed(raw_lines, line)
    ]
    allowed = next(
        (
            count
            for path, count in _UNLINKED_TODO_ALLOWLIST.items()
            if ("/" + posix_path).endswith("/" + path)
        ),
        0,
    )
    return errors + _check_site_cap(_UNLINKED_TODO_CAPS, unlinked, allowed)


def _classified_path_problem(root: Path, path: str) -> str | None:
    if not path.endswith("/"):
        return _listed_path_problem(root, path)
    directory = path[:-1]
    if "\\" in path or path.startswith("/") or directory != posixpath.normpath(directory):
        return "is not a normalized repository-relative path; write it as `dir/`"
    resolved = _resolve_exact_path(root, directory)
    if resolved is None or not resolved.is_dir():
        return "does not exist; remove the entry or move it to the new path"
    return None


def _invalid_comment_list_entries(root: Path) -> List[str]:
    return _invalid_site_cap_entries(root, _UNLINKED_TODO_CAPS) + [
        f"{path}: listed in _CLASSIFIED_COMMENT_PATHS but {problem}"
        for path in _CLASSIFIED_COMMENT_PATHS
        if (problem := _classified_path_problem(root, path))
    ]


def _report_invalid_allowlist_entries() -> int:
    root = Path.cwd()
    problems = (
        _invalid_xml_scan_list_entries(root)
        + _invalid_gpu_readback_list_entries(root)
        + _invalid_comment_list_entries(root)
    )
    for problem in problems:
        print(problem)
    if problems:
        print("    Fix the entry in build_defs/check_banned_patterns.py so no cap or exemption is")
        print("    left for a path that no file occupies.")
    return len(problems)


def _rule_applies_to_path(rule: _Rule, posix_path: str) -> bool:
    applies = not rule.applicable_path_prefixes or any(
        prefix in posix_path for prefix in rule.applicable_path_prefixes
    )
    exempt = any(prefix in posix_path for prefix in rule.exempt_path_prefixes)
    return applies and not exempt


def check_file(
    path: Path,
    *,
    check_method_complexity: bool = False,
    method_complexity_baseline: str | None = None,
    method_complexity_baseline_renamed_identifier: Tuple[str, str] | None = None,
    comment_baseline: str | None = None,
) -> List[Tuple[int, str, str]]:
    """Check a single file; return list of (line_number, description, remediation).

    `comment_baseline` is the earlier source that new comments are found against, empty for a new
    file and None to accept every unclassified comment.

    Lines marked `// NOLINT(banned_patterns)` or `// NOLINT(banned_patterns: reason)`
    are exempted.
    """
    try:
        raw = path.read_text(encoding="utf-8")
    except (UnicodeDecodeError, IOError):
        return []

    raw_lines = raw.splitlines()
    posix_path = path.as_posix()
    comment_lexemes = _comment_lexemes(raw, path.suffix)
    comment_blocks = _comment_blocks(raw, comment_lexemes) if path.suffix in _CPP_EXTS else []
    adr_pointer_offsets = frozenset(block.start for block in comment_blocks if _adr_pointer(block))
    errors = _check_banned_characters(raw, raw_lines)
    errors.extend(
        _check_comment_planning_references(
            raw, raw_lines, comment_lexemes, posix_path, adr_pointer_offsets
        )
    )
    if path.suffix not in _CPP_EXTS:
        return sorted(errors)

    errors.extend(_check_comment_policy(comment_blocks, raw_lines, posix_path, comment_baseline))
    stripped = _strip_comments_and_strings(raw)

    for rule in _RULES:
        if not _rule_applies_to_path(rule, posix_path):
            continue
        for m in rule.pattern.finditer(stripped):
            line = stripped.count("\n", 0, m.start()) + 1
            if _is_suppressed(raw_lines, line):
                continue
            errors.append((line, rule.description, rule.remediation))

    errors.extend(_check_ref_return_types(stripped, raw_lines, posix_path))
    errors.extend(_check_xml_scanning(raw, raw_lines, posix_path))
    errors.extend(_check_gpu_readbacks(stripped, posix_path))
    if check_method_complexity:
        errors.extend(
            _check_method_complexity(
                stripped,
                method_complexity_baseline,
                method_complexity_baseline_renamed_identifier,
            )
        )

    return sorted(errors)


def _iter_source_files(paths: List[Path]) -> List[Path]:
    result: List[Path] = []
    for p in paths:
        if p.is_file():
            if p.suffix in _SOURCE_EXTS:
                result.append(p)
        elif p.is_dir():
            if p.name in _EXCLUDED_DIRECTORY_NAMES or p.name.startswith(
                _EXCLUDED_DIRECTORY_PREFIXES
            ):
                continue

            for root, directory_names, file_names in os.walk(p):
                directory_names[:] = [
                    name
                    for name in directory_names
                    if name not in _EXCLUDED_DIRECTORY_NAMES
                    and not name.startswith(_EXCLUDED_DIRECTORY_PREFIXES)
                ]
                root_path = Path(root)
                result.extend(
                    root_path / name
                    for name in file_names
                    if Path(name).suffix in _SOURCE_EXTS
                )
    return sorted(result)


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "paths",
        nargs="*",
        help="Files or directories to check (default: donner/ and examples/)",
    )
    parser.add_argument(
        "--check-method-complexity",
        action="store_true",
        help="Apply the local Complex Method decision-point limit to the selected C++ files.",
    )
    parser.add_argument(
        "--complexity-baseline-ref",
        help=(
            "Git ref used to suppress definitions that already exceeded the complexity limit. "
            "A file renamed since the ref is compared with its baseline path, and a class "
            "renamed with the file matches under its new name. Requires --check-method-complexity."
        ),
    )
    parser.add_argument(
        "--comment-baseline-ref",
        help=(
            "Git ref that new comments are found against. A comment whose text is not in the "
            "file's version at the ref needs a comment policy prefix. Moving and rewrapping keep "
            "the text; a file renamed since the ref is compared with its baseline path."
        ),
    )
    parser.add_argument(
        "--require-allowlisted-files",
        action="store_true",
        help=(
            "Fail when an XML markup scan, GPU readback or comment policy list entry is "
            "malformed or names no file under the working directory."
        ),
    )
    parser.add_argument("--allowlist-only", action="store_true", help="Check that exempted paths still exist.")
    args = parser.parse_args(argv[1:])

    if args.allowlist_only:
        return int(bool(_report_invalid_allowlist_entries()))
    return _check_requested_paths(args)


def _resolve_baseline_commit(baseline_ref: str) -> str | None:
    """Resolve `baseline_ref` to a commit SHA, rejecting option-like or unknown refs."""
    completed = subprocess.run(
        ["git", "rev-parse", "--verify", "--end-of-options", f"{baseline_ref}^{{commit}}"],
        check=False,
        capture_output=True,
        text=True,
    )
    if completed.returncode != 0:
        return None
    return completed.stdout.strip()


def _renamed_sources(baseline_commit: str) -> Dict[str, str]:
    """Map each C++ file renamed since `baseline_commit` in the working tree to its old path."""
    completed = subprocess.run(
        [
            "git",
            "diff",
            "-M",
            "-l0",
            "-z",
            "--name-status",
            "--diff-filter=R",
            "--end-of-options",
            baseline_commit,
            "--",
        ]
        + [f"*{extension}" for extension in sorted(_CPP_EXTS)],
        check=False,
        capture_output=True,
        text=True,
    )
    if completed.returncode != 0:
        return {}
    fields = completed.stdout.split("\0")
    # Each rename is a status (R<similarity>), the old path, and the new path.
    return {
        fields[index + 2]: fields[index + 1]
        for index in range(0, len(fields) - 2, 3)
        if fields[index].startswith("R")
    }


class _Baseline(NamedTuple):
    commit: str
    # The baseline path of each C++ file renamed since `commit`, by its current path.
    renames: Dict[str, str]


# A file's complexity and comments are normally compared with the same version of it.
@functools.lru_cache(maxsize=1)
def _git_show(commit: str, path: str) -> str | None:
    completed = subprocess.run(
        ["git", "show", f"{commit}:{path}"], check=False, capture_output=True, text=True
    )
    return completed.stdout if completed.returncode == 0 else None


def _baseline_source(baseline: _Baseline, file_path: Path) -> Tuple[str | None, str, str]:
    """Return a C++ file's baseline source, or None if it is new, and its old and new paths."""
    relative_path = Path(os.path.relpath(file_path, Path.cwd())).as_posix()
    if relative_path not in baseline.renames and relative_path in baseline.renames.values():
        return None, relative_path, relative_path
    baseline_path = baseline.renames.get(relative_path, relative_path)
    return _git_show(baseline.commit, baseline_path), baseline_path, relative_path


def _complexity_baseline(
    baseline: _Baseline | None, file_path: Path
) -> Tuple[str | None, Tuple[str, str] | None]:
    """Return the stripped baseline source and any class rename implied by a file rename."""
    if baseline is None or file_path.suffix not in _CPP_EXTS:
        return None, None
    source, baseline_path, relative_path = _baseline_source(baseline, file_path)
    if source is None:
        return None, None
    renamed_identifier = (
        _renamed_identifier(baseline_path, relative_path)
        if baseline_path != relative_path
        else None
    )
    return _strip_comments_and_strings(source), renamed_identifier


def _comment_baseline(baseline: _Baseline | None, file_path: Path) -> str | None:
    """Return the source that new comments are found against: None without a baseline."""
    if baseline is None or file_path.suffix not in _CPP_EXTS:
        return None
    return _baseline_source(baseline, file_path)[0] or ""


def _prepare_baselines(args) -> Dict[str, _Baseline] | None:
    """Resolve each requested baseline by option name, or return None if a ref is invalid."""
    requested = {"--comment-baseline-ref": args.comment_baseline_ref}
    if args.check_method_complexity:
        requested["--complexity-baseline-ref"] = args.complexity_baseline_ref
    by_commit: Dict[str, _Baseline] = {}
    result: Dict[str, _Baseline] = {}
    for option, ref in requested.items():
        if not ref:
            continue
        commit = _resolve_baseline_commit(ref)
        if commit is None:
            print(f"ERROR: invalid {option}: {ref}", file=sys.stderr)
            return None
        if commit not in by_commit:
            by_commit[commit] = _Baseline(commit, _renamed_sources(commit))
        result[option] = by_commit[commit]
    return result


def _check_requested_paths(args) -> int:
    inputs = [Path(p) for p in args.paths] if args.paths else [Path("donner"), Path("examples")]
    files = _iter_source_files(inputs)
    if not files:
        print("No source files found to check.", file=sys.stderr)
        return 0

    total_errors = _report_invalid_allowlist_entries() if args.require_allowlisted_files else 0
    baselines = _prepare_baselines(args)
    if baselines is None:
        return 1
    for f in files:
        baseline, renamed_identifier = _complexity_baseline(
            baselines.get("--complexity-baseline-ref"), f
        )
        errors = check_file(
            f,
            check_method_complexity=args.check_method_complexity,
            method_complexity_baseline=baseline,
            method_complexity_baseline_renamed_identifier=renamed_identifier,
            comment_baseline=_comment_baseline(baselines.get("--comment-baseline-ref"), f),
        )
        for line, desc, remediation in errors:
            total_errors += 1
            print(f"{f}:{line}: {desc}")
            print(f"    {remediation}")

    if total_errors:
        print(
            f"\n{total_errors} banned pattern(s) found. See docs/coding_style.md "
            f"'Language and Library Features' for details.",
            file=sys.stderr,
        )
        return 1

    print(f"OK: {len(files)} file(s) checked, no banned patterns found.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
