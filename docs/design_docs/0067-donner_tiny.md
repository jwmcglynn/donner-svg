# Design: Donner Tiny

**Status:** Draft. The configuration exists and links no filter code. No size budget covers it.\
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

Full Donner is not the default yet
([#3855](https://github.com/jwmcglynn/donner-svg/issues/3855)): without settings, a build has
tiny-skia, basic text and filters. The `scripting` setting does not exist yet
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
- Measure the native program again, now that it links no filter library.

## Implementation Plan

- [x] Milestone 1: The configuration
  - [x] `--config=tiny` selects tiny-skia and basic text, without filters
  - [x] The `tiny` test variant builds the same configuration, and a `no_text` variant covers the
        tests whose results depend on text
  - [x] Measure the native baseline
  - [ ] Measure the WebAssembly baseline, with `text=true`: `--config=wasm` turns text off, so its
        size profile does not measure Tiny as defined here
- [x] Milestone 2: Filters as an optional library
  - [x] Link `FilterSystem` and the filter graph only when filters are built in
  - [x] Move the `SVGFilterElement` and `SVGFE*Element` classes into an optional target
  - [x] `tiny_dependency_audit_test`
  - [x] Warn when a document uses a filter that the build leaves out
  - [x] DOM tests for a document with filters in Tiny: read, edit, copy and save
- [ ] Milestone 3: Settings for projects that depend on Donner
      ([#3855](https://github.com/jwmcglynn/donner-svg/issues/3855))
  - [x] `donner.tiny()` in the module extension, with an attribute for each feature
  - [ ] Build Tiny and each single addition from an external module in CI
- [ ] Milestone 4: Size
  - [ ] Measure the native program without the filter libraries
  - [ ] Reduce the largest costs that the baseline shows, and record the change for each
  - [ ] Add native and WebAssembly budgets to CI

## Proposed Architecture

### How a feature is left out

A feature is left out **at link time, not with `#ifdef`**. Code that uses filters compiles the same in
every configuration and calls functions declared in one header. Which library defines them depends on
the setting:

```mermaid
flowchart TB
  users["StyleSystem, RenderingContext,<br/>SubDocumentAdmission, compositor"]
  header["filter_support<br/>FilterSupport.h"]
  real["filter_support_impl<br/>FilterSystem, filter graph and primitives"]
  none["filter_support_none<br/>reports no filter"]

  users --> header
  header -->|"filters = True"| real
  header -->|"filters = False"| none
```

This has two advantages over macros. Donner's libraries compile once for all test configurations
instead of once for each. And a configuration that nobody compiles cannot break unnoticed, because
only the choice of library differs.

Five headers are divided this way:

| Header                                                    | Asked by                          | With filters               | Without filters              |
| --------------------------------------------------------- | --------------------------------- | -------------------------- | ---------------------------- |
| `donner/svg/components/filter/FilterSupport.h`            | Style, render tree and compositor | `FilterSupport.cc`         | `NoFilterSupport.cc`         |
| `donner/svg/components/animation/AnimationFilterValues.h` | Animation                         | `AnimationFilterValues.cc` | `NoAnimationFilterValues.cc` |
| `donner/svg/FilterElements.h`                             | Parser, editing and copying       | `FilterElements.cc`        | `NoFilterElements.cc`        |
| `donner/svg/renderer/RendererDriver.h`                    | `RendererDriver`                  | `RendererDriverFilters.cc` | `RendererDriverNoFilters.cc` |
| `donner/svg/renderer/RenderSnapshotFilters.h`             | Render snapshots                  | `RenderSnapshotFilters.cc` | `RenderSnapshotNoFilters.cc` |

The renderer libraries compile again for each configuration anyway, so the last two rows select a source
file. The others select a library in a target without sources, and only through `implementation_deps`.
Code that uses the header then compiles the same in every configuration.

A few parts stay in every build. The CSS property `filter` keeps its parsed value, since its parser is
small and saves a second way to keep the text. The types of the filter graph stay too, because
`RendererInterface::pushFilterLayer` takes one.

The dependencies keep the direction of the [facade boundary](0076-svg_facade_boundary.md): the filter
systems do not depend on the element classes, and `svg_systems_facade_boundary_audit_test` checks
that in every configuration.

### Filter elements in the DOM

`<filter>` and its primitives stay in the tree in Tiny. Their attributes and children can be read,
changed, selected and saved. They have the class `SVGUnknownElement` instead of `SVGFilterElement` or
an `SVGFE*Element` class, so the typed functions of those classes are not available. A program that
uses them needs `filters = True`, and without it fails to link instead of failing at run time.

An element with a `filter` property is drawn without the filter. The first time that this happens in a
document, the renderer adds a warning to the `ParseWarningSink` of the draw, so that a missing effect
is easy to explain. This also covers a filter that Full Donner would refuse, for example one that is
over a limit: Full Donner may hide the element, and Tiny draws it.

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

Tiny with filters and the default configuration are the same program. The table is from before
Milestone 2, when Tiny still linked the filter elements and `FilterSystem`, so its first three rows are
too large.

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
| Tiny links no omitted feature                         | `tiny_dependency_audit_test`, a `configured_dependency_audit_test`                     |
| A document with filters survives reading and saving   | `document_with_filters_tests` and `document_parity_tests` in the `tiny` variant        |
| `donner.tiny()` and `--config=tiny` agree             | `tiny_settings_test`                                                                   |
| The settings work in a project that depends on Donner | BCR Preflight, which builds an external module (Milestone 3)                           |
| The size stays within its budget                      | `native_linked_size_budget_test` and the WebAssembly package size checks (Milestone 4) |

Until Milestones 3 and 4 are complete, their rows are plans and not guarantees.

## Security and Privacy

Tiny reads the same untrusted files with the same parser and limits as Full Donner. It has less code
that processes them: no FreeType, HarfBuzz or WOFF2 decoder, no filter code and no script engine.

Tiny does not evaluate filters. It builds no filter graph and does not load the images that only a
filter uses. The limits on filters therefore do not apply: an element whose filter is over a limit is
drawn without the filter, where Full Donner may hide it. A program must not rely on a filter to hide
content.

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
