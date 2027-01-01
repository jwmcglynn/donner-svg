# External SVG Document References

## Overview

Donner supports loading and rendering external `.svg` files referenced by `<image>`, `<use>`, and
`<feImage>` elements. Each element type uses a different rendering strategy:

- **`<image href="file.svg">`**: Renders the external SVG as an atomic image into the `<image>`
  viewport, respecting `preserveAspectRatio`. No CSS inheritance crosses the document boundary.
- **`<use href="file.svg">`**: Renders the entire external SVG as a nested sub-document.
  `context-fill` and `context-stroke` from the `<use>` element propagate into the sub-document.
- **`<use href="file.svg#id">`**: Renders only the element with the given ID from the external
  document, positioned at the `<use>` element's location.
- **`<feImage href="file.svg">`**: Renders the external SVG into the filter primitive subregion.
- **`fill="url(file.svg#id)"`**, **`fill="url(data:...#id)"`** and **`stroke`**: Paint with a
  gradient of another SVG file or of the SVG document in the `data:` URL. The gradient has the
  styles of its own document. Patterns in other documents are not supported; these references use
  the fallback color.

Sub-documents are parsed in `ProcessingMode::SecureStatic` mode (SVG2 §2.7.1), which prevents
them from loading their own external resources or executing scripts. This enforces a strict
document boundary and prevents infinite recursion.

### Key guarantees

1. Sub-documents never load their own external resources.
2. Circular references (`A → B → A`) are detected and rejected by `SubDocumentCache`.
3. `<image>` rendering does not inherit CSS state from the parent document.
4. `<use>` fragment rendering resolves against the external document, not the parent.

## Architecture Snapshot

### Data flow

```mermaid
flowchart TD
    A["Element with external href"] --> B[ResourceManagerContext::loadResources]
    B --> C{MIME type?}
    C -->|image/svg+xml| D[SubDocumentCache::getOrParse]
    C -->|image/png, etc.| E[ImageLoader]
    D --> F[SVGParser::ParseSVG in SecureStatic mode]
    F --> G[Cached SVGDocumentHandle]
    G --> H{Element type?}
    H -->|image| I[LoadedSVGImageComponent]
    H -->|use| J[ExternalUseComponent]
    E --> K[LoadedImageComponent]
    I --> L[RendererDriver::drawSubDocument]
    J --> M[RendererDriver: drawSubDocument or drawExternalUseInstance]
    K --> N[RendererDriver::drawImage]
```

### Components

**`SubDocumentCache`** (`donner/svg/components/resources/SubDocumentCache.h`)

Stored on `Registry::ctx()`. Caches parsed sub-documents by resolved URL and guards against
circular loads via a `loading_` set. When `getOrParse` is called for a URL that is already in the
loading set, it returns `std::nullopt`.

**`Reference`** (`donner/svg/graph/Reference.h`)

Parses href strings into their document URL and fragment components. Supports same-document
(`#id`), external whole-document (`file.svg`), and external fragment (`file.svg#id`) references.
Data URLs are treated as non-external.
In a document with a URL (`SVGDocument::Settings::documentUrl`), a reference to that URL is also
same-document. `Reference::isExternal(const Registry&)` compares them.

**`ProcessingMode`** (`donner/svg/core/ProcessingMode.h`)

Controls feature availability per SVG2 §2.7.1. Sub-documents use `SecureStatic`, which disables
external resource loading, script execution, and animations.

**`ResourceManagerContext`** (`donner/svg/components/resources/ResourceManagerContext.h`)

Detects `image/svg+xml` content during resource loading (by MIME type or `.svg` file extension)
and routes SVG content to `SubDocumentCache` instead of raster image decoding.

**`ImportedGradients`** (`donner/svg/renderer/ImportedGradients.h`)

Holds a copy of the computed gradient for each URL and fragment ID in another document that the
document paints with. Shapes and text resolve their paint to the copy, so the renderers do not know
that it comes from another document. Each pass that instantiates the render tree updates the copies
that it needs and removes the others. The copy is used instead of a reference into the other
document because drawing would otherwise need the access of that document, and another use of it
could restyle the gradient. The document in the URL is separate from an `<image>` or `<use>` of the
same URL, whose viewport differs. `userSpaceOnUse` percentages refer to the viewport around the
gradient in its own document.

If a limit refuses the document, the copy is an empty gradient that says so. It paints the fallback,
or nothing without one, but a `<mask>` that uses it shows nothing, because the gradient could have
hidden something. A URL that cannot be read is not a refusal: it uses the fallback in a mask, too.

A file is requested only if the render tree needs it, so nothing is requested for an element with
`display: none`. The request goes through the same fetch cache, attempt limit and byte limit as the
files of `<image>` and `<use>`, and each URL is requested once for all of them. The secure modes
refuse a file, also one that was loaded before the mode changed.

Referenced files are loaded before the final render tree is built. The resource loader, and a parser
that the application supplies, run outside the pass, because they can read styles or edit the
document. A pass that needs them records the reference and uses the fallback. After the pass,
`RenderingContext::instantiateRenderTreeInterruptibly` loads what is missing and repeats the pass.
The number of passes is limited, and what is still missing then is loaded for the next frame. The
same applies if the document that such a parser returned must be prepared again, because the
application edited it or the media settings changed. Elements that an `<feImage>` draws get their
instances only during the drawing, so the pass looks up their paint in advance, for the filters that
drawn elements use. This includes the targets of each `<use>`, the masks, the patterns, the markers
and the filters among them.

In `ThreadingMode::ConcurrentDom`, the loader and the parser of the application must also not run
while the document is locked, so the references stay recorded.
`RendererDriver::acquireWriteAccessWithPrefetchedResources` fetches and parses the documents before
the next pass, and each of them invalidates the rendering instances and the stored filter images.
`RendererDriver::draw` and `captureRenderSnapshot` repeat the pass at once, so their first frame is
complete. A caller that holds the lock itself, `drawInterruptibly` and `Renderer::renderElement`
paint the fallback until the next frame.

A `url()` in `fill` or `stroke` of an imported style sheet is resolved against the URL of that
sheet.

**`RendererDriver`** (`donner/svg/renderer/RendererDriver.cc`)

Handles three sub-document rendering paths:
- `LoadedSVGImageComponent`: renders into the `<image>` viewport with `preserveAspectRatio`.
- `ExternalUseComponent` without fragment: renders the whole external SVG.
- `ExternalUseComponent` with fragment: renders only the referenced element, positioned at the
  `<use>` element's transform.

Context paint (`context-fill`/`context-stroke`) is passed from the `<use>` element into the
sub-document's rendering context via `RenderingContext::setInitialContextPaint`.

## API Surface

### ECS components

| Component | Stored on | Purpose |
|-----------|-----------|---------|
| `LoadedSVGImageComponent` | `<image>` entity | Holds `SVGDocumentHandle` for an external SVG image |
| `ExternalUseComponent` | `<use>` entity | Holds `SVGDocumentHandle` + optional fragment ID |
| `LoadedImageComponent` | `<image>` entity | Holds decoded raster image (existing, unchanged) |

### `SubDocumentCache` API

```cpp
// Get or parse a sub-document from raw SVG bytes. Returns nullopt on
// failure or circular reference.
std::optional<SVGDocumentHandle> getOrParse(
    const RcString& resolvedUrl,
    const std::vector<uint8_t>& svgContent,
    const ParseCallback& parseCallback,
    std::vector<ParseError>* outWarnings);

// Look up a previously cached sub-document.
std::optional<SVGDocumentHandle> get(const RcString& resolvedUrl) const;

// Check if a URL is currently being loaded (recursion detection).
bool isLoading(const RcString& resolvedUrl) const;
```

### `Reference` API

```cpp
bool isExternal() const;                   // true for "file.svg" or "file.svg#id"
bool isExternal(const Registry&) const;    // the same, but false for the URL of the document
std::string_view documentUrl() const;      // "file.svg" from "file.svg#id"
std::string_view fragment() const;         // "id" from "file.svg#id" or "#id"

// Resolve same-document references such as "#id".
std::optional<ResolvedReference> resolve(Registry& registry) const;

// Resolve fragment against an external document's registry.
std::optional<ResolvedReference> resolveFragment(Registry& registry) const;
```

## Security and Safety

### Trust boundaries

```mermaid
flowchart TB
    subgraph "Trusted: Parent Document"
        A[SVG Parser] --> B[Document Tree]
        B --> C[RendererDriver]
    end

    subgraph "Untrusted: External SVG File"
        D[File bytes from ResourceLoader]
        D --> E[SVG Parser in SecureStatic mode]
        E --> F[Sub-document Tree]
    end

    C -.->|"Render into parent viewport"| F
    B -.->|"href URL"| D
```

### Threat mitigations

| Threat | Mitigation |
|--------|------------|
| Path traversal (`../../etc/passwd`) | `SandboxedFileResourceLoader` rejects escaping paths |
| Infinite recursion (A→B→A) | `SubDocumentCache::isLoading()` recursion guard |
| Resource exhaustion | Sub-documents inherit existing parser and loader limits |
| Information leak via sub-document | `SecureStatic` mode blocks nested external resource loading |
| Cross-origin escalation | Only local file loading is supported; no network fetching |

## Testing and Observability

### Golden tests (`donner/svg/renderer/testdata/`)

| Test file | Coverage |
|-----------|----------|
| `image-external-svg-basic.svg` | Basic external SVG image rendering |
| `image-external-svg-viewbox.svg` | External SVG with viewBox scaling |
| `image-external-svg-par.svg` | External SVG with `preserveAspectRatio` |
| `use-external-svg.svg` | Whole-document external `<use>` |
| `use-external-svg-fragment.svg` | Fragment reference through `<use>` |
| `use-external-context-paint.svg` | `context-fill`/`context-stroke` inheritance |
| `feimage-external-svg.svg` | External SVG through `<feImage>` |

### Unit tests

- **`SubDocumentCache_tests.cc`** (`donner/svg/components/resources/tests/`): cache hit/miss,
  recursion detection, secure mode enforcement, parse failure handling.
- **`ExternalPaintServer_tests.cc`** (`donner/svg/renderer/tests/`): gradients in other files and in
  `data:` URLs, the requests for them, their updates, fallbacks and limits.
- **`Reference_tests.cc`** (`donner/svg/graph/tests/`): URL and fragment parsing for
  same-document, external, and data URL references.
- **`UrlLoader_tests.cc`** (`donner/svg/resources/tests/`): MIME type detection for SVG and raster
  file extensions.

To add a new golden test: create an SVG test file in `testdata/`, add a reference SVG in
`testdata/` for the external resource, render the expected output to `testdata/golden/`, and add
an `INSTANTIATE_TEST_SUITE_P` entry in `Renderer_tests.cc`.

## Limitations and Future Extensions

- **SVG view specification fragments** (`file.svg#svgView(...)`) are not supported.
- **Network fetching** is not supported; only local files and data URLs work.
- **Recursive external loading** from within sub-documents is blocked by `SecureStatic` mode.
- **Interactive sub-documents** and event propagation into referenced SVGs are not supported.
