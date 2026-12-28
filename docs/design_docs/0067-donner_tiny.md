# Design: Donner Tiny

**Status:** Draft. The configuration exists. Filters are not yet a separate library, and no size
budget covers it.\
**Author:** Claude Opus 5.6\
**Requested by:** Jeff McGlynn\
**Created:** 2026-10-14\
**Tracking issue:** [#2248](https://github.com/jwmcglynn/donner-svg/issues/2248)

## Summary

Donner Tiny is the smallest configuration of Donner's SVG engine, for programs that show SVG files
and cannot spend much space on it. It keeps the SVG parser, the DOM and CSS, draws with the CPU
renderer, and leaves out the large optional parts. This is the goal for both configurations:

| Feature                 | Donner Tiny           | Full Donner                     | Setting that changes it |
| ----------------------- | --------------------- | ------------------------------- | ----------------------- |
| SVG parser, DOM and CSS | Included              | Included                        |                         |
| Renderer                | tiny-skia, on the CPU | Geode, on the GPU               | `renderer`              |
| Text                    | Basic                 | Full: HarfBuzz, FreeType, WOFF2 | `text`, `text_full`     |
| Filters                 | Not linked            | Included                        | `filters`               |
| Scripting               | Not linked            | Included                        | `scripting`             |

Today, Tiny does not draw filters but still links the code that reads them (Milestone 2). Full Donner
is not the default yet ([#3855](https://github.com/jwmcglynn/donner-svg/issues/3855)): without
settings, a build has tiny-skia, basic text and filters. The `scripting` setting does not exist yet
([0027-2](0027-2-scripting.md)).

Tiny is a set of defaults, not a fork. Each feature can be added back on its own, and there is one
parser, one DOM and one renderer interface to maintain.

## Goals

- **An omitted feature costs nothing.** Tiny links no filter, Geode, HarfBuzz, FreeType, WOFF2 or
  QuickJS code. A dependency audit fails if it does.
- **The DOM is complete.** A document has the same elements, attributes, text, selectors, editing
  functions and saved source in Tiny as in Full Donner. Only drawing differs.
- **Every setting works alone.** `donner.tiny(filters = True)` and the other single additions build
  from a module that depends on Donner, and CI builds them.
- **The size is known and does not grow unnoticed.** CI has a budget for a native program and for the
  WebAssembly module.

## Non-Goals

- **A drawing API without SVG.** Tiny is an SVG engine. A canvas-style API and Lottie playback are
  separate products that would need their own design.
- **A different renderer.** Tiny draws the same pixels as the default build with the same features.
- **Matching the size of libraries without a DOM or CSS.** Their numbers are useful for comparison,
  not as a target.
- **Removing text.** `text = False` stays available, but icons and diagrams commonly contain text, so
  Tiny keeps it.

## Next Steps

- Measure `donner_wasm` for the baseline in [Size](#size).
- Split the filters into their own library (Milestone 2).

## Implementation Plan

- [x] Milestone 1: The configuration
  - [x] `--config=tiny` selects tiny-skia and basic text, without filters
  - [x] The `tiny` test variant builds the same configuration, and a `no_text` variant covers the
        tests whose results depend on text
  - [x] Measure the native baseline
  - [ ] Measure the WebAssembly baseline, with `text=true`: `--config=wasm` turns text off, so its
        size profile does not measure Tiny as defined here
- [ ] Milestone 2: Filters as an optional library
  - [ ] Link `FilterSystem` and the filter graph only when filters are built in
  - [ ] Move the `SVGFilterElement` and `SVGFE*Element` classes into an optional target
  - [ ] `tiny_dependency_audit_test`
  - [ ] Warn when a document uses a filter that the build leaves out
  - [ ] DOM tests for a document with filters in Tiny: read, edit, copy and save
- [ ] Milestone 3: Settings for projects that depend on Donner
      ([#3855](https://github.com/jwmcglynn/donner-svg/issues/3855))
  - [x] `donner.tiny()` in the module extension, with an attribute for each feature
  - [ ] Build Tiny and each single addition from an external module in CI
- [ ] Milestone 4: Size
  - [ ] Reduce the largest costs that the baseline shows, and record the change for each
  - [ ] Add native and WebAssembly budgets to CI

## Proposed Architecture

### How a feature is left out

A feature is left out **at link time, not with `#ifdef`**. Code that uses filters compiles the same in
every configuration and calls functions declared in one header. Which library defines them depends on
the setting:

```mermaid
flowchart TB
  users["StyleSystem, RenderingContext,<br/>RendererDriver, ElementClone"]
  header["filter_system<br/>FilterSystem.h"]
  real["filter_system_impl<br/>filter graph and primitives"]
  none["filter_system_none<br/>reports no filter"]

  users --> header
  header -->|"filters = True"| real
  header -->|"filters = False"| none
```

This has two advantages over macros. Donner's libraries compile once for all test configurations
instead of once for each. And a configuration that nobody compiles cannot break unnoticed, because
only the choice of library differs.

The dependencies keep the direction of the [facade boundary](0076-svg_facade_boundary.md): the filter
systems do not depend on the element classes, and `svg_systems_facade_boundary_audit_test` checks
that in every configuration.

### Filter elements in the DOM

`<filter>` and its primitives stay in the tree in Tiny. Their attributes and children can be read,
changed, selected and saved. They have the class `SVGUnknownElement` instead of `SVGFilterElement` or
an `SVGFE*Element` class, so the typed functions of those classes are not available. A program that
uses them needs `filters = True`, and without it fails to link instead of failing at run time.

An element with a `filter` property is drawn without the filter. Today nothing reports that.
Milestone 2 adds a warning, once for each document, so that a missing effect is easy to explain.

### Text

Tiny uses `TextBackendSimple`: TrueType, OpenType and WOFF fonts, with kerning and without the shaping
that Arabic and Indic scripts need. `text_full = True` adds it.

## Size

The baseline for `//examples:svg_to_png`, a native program that parses, draws and writes a PNG file:

| Configuration        |     Bytes | Difference from Tiny |
| -------------------- | --------: | -------------------: |
| `--config=tiny`      | 5,285,815 |                      |
| Tiny without text    | 4,829,863 |             -455,952 |
| Tiny without WebP    | 5,182,871 |             -102,944 |
| Tiny with filters    | 5,423,843 |             +138,028 |
| Default              | 5,423,843 |             +138,028 |
| `--config=text-full` | 6,325,459 |           +1,039,644 |

Tiny with filters and the default configuration are the same program. Tiny still
links the filter elements and `FilterSystem`, which are part of the core libraries; Milestone 2 removes
them.

Built for x86-64 Linux at revision `01033021c` with the changes that introduce this table, using `-c opt`,
`-Os`, `-ffunction-sections`, `-fdata-sections`, `-fvisibility-inlines-hidden`, `--gc-sections` and
`--icf=safe`, with Tracy off. `donner_wasm`, the WebAssembly renderer module, is not measured yet.

`tools/ci/native_linked_size.py` measures the native program. It counts the bytes of the program itself
and leaves out symbols and debug information. [Design 0055](0055-binary_size.md) describes the flags
that reduce the size of any configuration.

## Testing and Validation

| Claim                                                 | Test                                                                                   |
| ----------------------------------------------------- | -------------------------------------------------------------------------------------- |
| Unit tests pass in Tiny                               | The `tiny` variant of `donner_cc_test`, part of `bazel test //...`                     |
| Unit tests pass without text                          | The `no_text` variant                                                                  |
| Tiny links no omitted feature                         | `tiny_dependency_audit_test`, a `configured_dependency_audit_test` (Milestone 2)       |
| A document with filters survives reading and saving   | DOM tests in the `tiny` variant (Milestone 2)                                          |
| `donner.tiny()` and `--config=tiny` agree             | `tiny_settings_test`                                                                   |
| The settings work in a project that depends on Donner | BCR Preflight, which builds an external module (Milestone 3)                           |
| The size stays within its budget                      | `native_linked_size_budget_test` and the WebAssembly package size checks (Milestone 4) |

Until Milestones 2 to 4 are complete, their rows are plans and not guarantees.

## Security and Privacy

Tiny reads the same untrusted files with the same parser and limits as Full Donner. It has less code
that processes them: no FreeType, HarfBuzz or WOFF2 decoder, and no script engine. Until Milestone 2,
it still builds the graph of each filter and loads the images that the graph uses, within the same
limits, although it draws neither. An element whose filter exceeds a limit is hidden, as in every
configuration.

## Reversibility

The setting is a build option. An application that needs a feature back changes one line in its
`MODULE.bazel`.

## Alternatives Considered

- **Remove filters with `#ifdef`.** Simple, but each source file with a macro compiles separately for
  each test configuration, and the filter element classes appear in lists that many files share.
- **Remove the filter elements from the parser.** Smaller, but saving a document in Tiny would lose
  its filters.
- **A separate small engine without DOM and CSS.** Smaller still, but it would be a second SVG
  implementation with its own differences from the specification.

## Open Questions

- **Does Tiny include WebP images and threads?** Both are on by default in Full Donner. WebP costs
  102,944 bytes; threads are not measured yet.
- **Should animation be optional too?** It is part of Tiny now. If the baseline shows that it is one
  of the largest parts, it could become a setting like filters.
