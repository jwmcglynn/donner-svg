# Donner Threat Model {#DonnerThreatModel}

This document describes the security boundaries for Donner v0.8. It is for application developers
embedding Donner, contributors changing parsers or renderers, and operators packaging the editor.
Donner v0.8 is the only supported release line; see
[`SECURITY.md`](https://github.com/jwmcglynn/donner/blob/main/SECURITY.md).

## Security goals {#ThreatModelGoals}

Donner aims to:

- parse and render untrusted SVG, XML, CSS, image, and font bytes without memory corruption;
- reject documents whose retained state or processing work exceeds defined limits;
- keep the last valid DOM, editor document, and presented frame usable after malformed input,
  resource refusal, cancellation, or device loss;
- prevent document content from gaining filesystem, network, shader-compilation, or release
  authority that the host did not explicitly grant;
- bind local file changes to an intentional user or tool request without following an unexpected
  link or special file; and
- publish only the reviewed source and artifacts for an exact release candidate.

These are safety boundaries, not conformance promises. A correctly rejected SVG may still be valid
according to the SVG specification when it exceeds Donner's resource limits.

## System and trust boundaries {#ThreatModelBoundaries}

```mermaid
flowchart LR
  document[Untrusted SVG, XML, CSS, images, and fonts]
  localInput[Clipboard, source edits, files, and replay records]
  mcp[Trusted local MCP pipe peer]
  embedder[Embedding application]
  build[Reviewed source and dependencies]

  inputGate[Editor input admission and capability policy]
  mcpGate[Local MCP dispatch and argument checks]
  parser[Bounded document and replay parsers]
  dom[Live DOM and editor state]
  renderer[CPU or GPU renderer]
  hostGate[Explicit host capability boundary]
  host[Host capabilities]
  artifact[Release artifacts]

  document --> parser --> dom --> renderer
  localInput --> inputGate --> parser
  mcp --> mcpGate --> inputGate
  mcpGate --> dom
  embedder --> hostGate
  dom --> hostGate --> host
  build --> artifact

  hostGate -. explicit resource-loader capability .-> parser
  embedder -. trusted raw shader API .-> renderer
```

The arrows show admission and authority boundaries, not a claim that every required check is
enforced today. The controls and remaining validation requirements are described below.

The following principals are distinct:

- A **document author** controls document bytes and all values derived from them. The author is not
  trusted by the parser, resource manager, editor, or renderer.
- The **local editor user** chooses files, clipboard actions, saves, exports, and replay operations.
  Donner assumes the operating-system account and its explicitly selected paths belong to that user.
- An **MCP pipe peer** controls every argument sent to the editor-control server. The server is a
  local developer tool with the same authority as its launching process; it is not a remote or
  multi-user service.
- An **embedding application** may grant external-resource access, raw GPU shader access, window or
  surface handles, and output destinations. Those are host capabilities, not document capabilities.
- A **build or release actor** controls dependency resolution, build inputs, and artifact selection.
  Release authorization is separate from document-processing safety.

## Untrusted document processing {#ThreatModelDocuments}

### SVG, XML, and CSS {#ThreatModelParsing}

The default SVG parser admits at most 16 MiB of encoded or expanded SVG. XML parsing separately
bounds tree nodes, structural depth, attributes, entity declarations, entity nesting,
substitutions, and expanded entity text. SVG projection, CSS parsing, selectors, path data, points,
references, shadow trees, and retained computed state have independent cardinality and work limits.
Checked arithmetic protects sizes, offsets, and aggregate reservations.

SVGZ inflation uses the same maximum as plain SVG input. External XML entities are not fetched or
expanded. `foreignObject` content is not executed. Scripts run only in builds with the `scripting`
setting; see [Scripts](#ThreatModelScripts).

Resource limits are part of the public security behavior. An embedder may choose stricter parser
options but must not assume that increasing one limit safely increases related recursion, work, or
retained-memory limits.

### Scripts {#ThreatModelScripts}

The `scripting` setting is on by default in Bazel modules that depend on Donner, and off in the CMake
build and in Donner Tiny. Without it, a program that uses Donner contains no script engine. With
it, parsing a document runs the document's scripts, unless the application sets
`SVGParser::Options::runScripts` to false. Scripts never run in the secure processing modes, in SVG
images, or in the document that the user edits in the editor, whose Preview runs them in a copy.

A script is as untrusted as the rest of the document. It gets the DOM of its own document and the
JavaScript language, and nothing else: no files, network, processes, modules, real time, or other
documents. Each document has its own engine. Limits bound the time of each call, the memory and stack
of the engine, and the elements, text, listeners and timers that a script adds. Reaching one
leaves the document usable. Most of them end the scripts of that document.

These risks remain:

- The engine, QuickJS-NG, is a large C library that runs in the process of the application. A memory
  error in it can give a document control of that process. An application that opens files from
  strangers and does not need scripts should build without them. One that needs them should run Donner
  in a process with few rights.
- A script can change what the document shows at any time, also in answer to the user's input. An
  application must not treat a picture as proof of what the file contains, and should set
  `runScripts` to false before it saves a document.
- Each event and each `setTime` call can use its whole time limit. An application with many documents
  should use lower limits in `SVGParser::Options::scriptLimits`.
- A script can set an address, for example of an image. The application's resource loader, if there is
  one, gets it like an address in the file, so it can carry data of the document. The same is true for
  a link that the user clicks, also in the editor's Preview.
- In WebAssembly, browsers keep a second stack for calls, and the engine can only estimate its use from
  the active calls. If a script overflows it, the browser stops the module. A larger
  `scriptLimits.stackBytes` makes that possible. Nothing detects an overflow of the stack in linear
  memory, so scripts do not run on a thread that has less than 256 KiB of it left. This does not
  protect Donner's own work, such as parsing. Give a module the stack that the
  [getting started page](getting_started.md) asks for.
- A script controls the text of its errors. Escape it like any other text of the document.

### References and nested documents {#ThreatModelReferences}

Internal references, including `use`, gradients, patterns, markers, masks, clip paths, filters,
text paths, and `feImage`, are graph inputs. Each consumer must enforce cycle detection together
with an acyclic depth or aggregate-work limit. Shadow-tree and external-subdocument construction
also bound generated entities, parse attempts, retained documents, and parsed payload.

Nested SVG images use secure-static processing and share the root document's resource family
budget: by default at most 128 MiB of retained content, and at most 64 MiB of caches that the Geode
renderer charges to it, so 192 MiB of charges together. The copies that the software renderer keeps
of images and paths are not charged to it. Nested images cannot introduce another layer of SVGZ
compression or gain external-resource access.

### External resources {#ThreatModelResources}

Donner performs no general network fetch by itself. An application grants external-resource
authority by installing `ResourceLoaderInterface` on a document. No loader means no external
resource access, and secure processing modes refuse external image loads, gradients in other files
and all document font loads. Embedded data URI images and gradients need no loader.

Images, files for `<use>`, gradients that `fill` and `stroke` reference in other SVG files, style
sheet imports and fonts all reach the loader through the same call with the same limits. The call
receives only the URL, without the kind of reference or a request mode, so a policy that depends on
them is not possible. An SVG file that a gradient comes from is processed in secure static mode and
loads nothing itself.

The loader is an application security boundary. It must enforce URL policy, credentials, redirects,
protocols, response limits, decompression limits, caching, cancellation, and tenant or origin scope
before returning bytes. Donner's CLI uses a descriptor-relative loader confined to the input
document's directory; it rejects absolute paths, parent traversal, symlinks, non-regular files, and
oversized resources.

A `<use>` that references an external document inherits the host's supported computed styles in
each occurrence. Explicit child declarations and `context-fill`/`context-stroke` keep their own
paint semantics, and ordinary inherited gradients keep the host resource identity while using the
consuming shape's bounds. Inherited host patterns, markers, URL cursors, and URL-based masks,
clips, or filters are refused at this boundary rather than resolving their IDs in the child
document. Full shadow stylesheet scoping and merging host `@font-face` catalogs are not supported.

### Images, fonts, and filters {#ThreatModelMedia}

Raster input is limited by encoded bytes, supported magic, dimensions, checked RGBA size,
decode-amplification ratio, and aggregate document bytes. Animated GIF and WebP images additionally
bound frame count, post-clamp duration, per-pass and per-draw decode work, and retained index and
canvas bytes under the document's decoded-image budget, and show only frame 0 in secure static
mode. Decode work counts canvas bytes and, for WebP, a frame's encoded size. GIF also bounds LZW
expansion. WebP decodes through libwebp. A still file whose canvas and frame sizes disagree, or an
animated file that is truncated or has a frame outside its canvas, is refused before pixels are
allocated. A still file that ends after its canvas size, before any frame, is admitted by that size
and then fails to decode. The memory that libwebp holds while it decodes is limited by the
dimensions of the image or frame, and to 128 MiB, separately from the decoded-image budget, which
counts pixels. While it indexes an animated file, that memory has a fixed limit whatever the file
holds. Nested SVG follows the secure subdocument path.

Document fonts are untrusted. WOFF, WOFF2, sfnt, TrueType, and CFF processing uses input, output,
table, transform, glyph-complexity, and aggregate validation-work limits. The compact text backend
refuses untrusted fonts because its outline API has no byte-length parameter. Catalog fonts are
compiled identities fetched from the package origin with redirect refusal, exact byte limits, and
SHA-256 verification.

Filter planning bounds graph nodes, primitive data, surface dimensions and area, executions, work,
and live intermediate memory. The default frame-memory ceiling is 128 MiB for WebAssembly and
256 MiB for native rendering. New allocation and dispatch paths must check the applicable budget
before work begins; a limit in a later rendering stage does not cover earlier work.

### Limits and errors in masks {#ThreatModelMaskLimits}

A mask that lacks a part because of a limit hides the element that it is applied to, because the part
could have hidden the element. An error of the document is different: it has a defined result, and the
mask shows that result. These cases are easy to confuse:

- A `calc()` with more than 512 parts, or nested more than 64 deep, is an error. CSS Values and Units
  treats such a calculation as invalid, so its declaration is ignored. CSS requires support for 32
  parts and 32 levels.
- A relative URL in a style sheet from a `data:` URL is an error, because such a sheet has no base
  URL. A style sheet whose own URL is longer than 4,096 bytes is not loaded, which is a limit.
- A file that uses itself through other files, without an end, reaches the limit of 64 loaded files,
  so the `<use>` that is refused counts as a limit.
- An event that a limit refused is not a part of the document. The document stays as it was before the
  event.

## Editor boundaries {#ThreatModelEditor}

The v0.8 editor parses and renders untrusted SVG in its own process. A document can therefore reach
the parser, layout, CPU decoder, GPU driver, and editor worker within that process. Process
isolation is not a v0.8 boundary.

Source-pane typing parses only the siblings around the edit, with the parser's limits, and checks
the document's source size, node, depth, attribute and entity limits before it changes the DOM. If
that is not enough, it reads the whole pane text once with the limits of a file load. Text that is
invalid or over a limit stays a draft in the pane, and the last valid DOM stays. Only tests and
fuzzers compare the result with a fresh parse. Clipboard fragments pass through the SVG parser
before DOM mutation. New code must apply size limits before making unbounded clipboard or undo
copies, not only when the final parse begins.

File open, save, export, recording, and capture are local capabilities. Reads must be nonblocking,
regular-file checked, and bounded before allocation. Writes must not follow symlinks or race through
mutable path components; temporary outputs must be created exclusively and committed atomically.

### Replay files {#ThreatModelReplay}

`.rnr` files are untrusted documents, not scripts with host authority. Parsing bounds file and line
bytes, frames, items, strings, dimensions, duration, and pixel work. Playback separately reserves
frames, pixel-frames, semantic actions, selection changes, input mutations, and source-rewrite work.
Retained diagnostics also require an aggregate byte and item budget. At the v0.8 source-review
checkpoint, the replay collector had not yet enforced its declared diagnostics budget;
[issue #1422](https://github.com/jwmcglynn/donner/issues/1422) tracks validation and disposition
before release qualification.

Replay-relative SVG paths stay below the replay directory through descriptor-relative, no-follow
loading. Replays disable normal editor filesystem actions and replace the host clipboard with an
isolated in-memory clipboard. Helper subprocesses use fixed executable identities, discrete argv
values, output caps, deadlines, and process-group termination.

## Editor-control MCP server {#ThreatModelMcp}

The editor-control MCP server is a local, trusted developer tool. It reads JSON-RPC messages over
stdio, has no network listener, and provides one in-process editor session. Possession of its pipes
grants the launching user's intended tool authority, including caller-selected SVG and replay paths,
captures, recordings, rebuilds, and restarts. Do not expose its pipes through a remote, shared, or
less-privileged service.

Tool descriptions and JSON schemas document shape; handlers remain responsible for finite numeric
ranges, byte and cardinality limits, regular-file checks, output confinement, deadlines, and parser
admission. The transport must reject missing, negative, malformed, or over-limit `Content-Length`
before allocation or a blocking read. Model output and tool arguments are always untrusted data,
even though the pipe peer itself is trusted to request local operations.

The server is not a security sandbox, authorization service, or multi-tenant boundary. Source
revision fields prevent stale edits; they do not authenticate a caller.

## Browser and WebAssembly boundaries {#ThreatModelBrowser}

The browser editor is a static package. Untrusted SVG is copied into WebAssembly and rendered to
pixels; it is not inserted as active browser SVG or HTML. The page-to-worker mirror has a fixed,
asserted memory layout and transfers values rather than native pointers.

WebAssembly threads require cross-origin isolation. The deployment must provide correct TLS,
COOP/COEP headers or the packaged same-origin isolation worker, immutable versioned asset paths,
same-origin catalog fonts, and old-bundle retention appropriate to the release policy. These are
deployment controls and cannot be proved by library source alone.

Standalone renderer Wasm exports form a separate C ABI. Every pointer and length pair must be
validated against linear memory, dimensions and output sizes must be checked before allocation,
and ownership must remain explicit across synchronous and Asyncify/WebGPU paths.

## GPU boundary {#ThreatModelGpu}

Document content selects geometry, paint, textures, sizes, and draw work, but it does not provide
shader source. Production WGSL is validated and projected at build time into the one representation
used by the platform: MSL on Metal, SPIR-V on Vulkan, or WGSL in the browser. Generated interfaces,
binding maps, declared buffer lengths, and native entry points must describe the same program.

The `gpu::Device` interface is an internal, trusted same-process capability in v0.8. Raw WGSL, MSL,
or SPIR-V passed through that interface is trusted application code, never document data. The caller
must supply metadata that exactly matches raw shader resource use and entry-point requirements.
Donner validates descriptor shape and resource handles but cannot infer the security intent of
arbitrary application shaders.

CPU-to-GPU sizes, strides, offsets, origins, counts, indices, and allocation totals use checked or
widened arithmetic. Resource handles carry device and generation identity. Mapping, export,
submission, surface, cancellation, device-loss, and teardown paths must preserve ownership until
the backend has retired every use. Ordinary rendering has no CPU readback fallback; export,
screenshot, pixel query, diagnostics, and tests are explicit readback capabilities.

## Build, package, and release boundary {#ThreatModelRelease}

Dependencies and generated inputs are executable supply-chain inputs. Release builds must bind
reviewed source, resolved dependency state, build identity, qualification evidence, security review,
artifact inventories, and final artifact digests into one immutable candidate. Publication must
verify that candidate and promote its exact bytes without rebuilding or selecting a different
artifact by mutable name. The v0.8 review is checking the current publication path against this
requirement.

Source, CLI, editor, and documentation packages must use explicit intended-file inventories or an
equivalent privacy check. They must exclude credentials, private paths, local configuration,
developer worktrees, internal handoffs, undeclared corpora, and unrelated test output. The v0.8
source-review checkpoint found private local paths and internal handoff material in its candidate
source archive. The affected members are intentionally omitted here to avoid redisclosure;
[issue #1422](https://github.com/jwmcglynn/donner/issues/1422) requires a clean intended-file
inventory before publication. Archive readers reject absolute paths, traversal, duplicates,
links, special files, excessive members, and excessive expanded bytes.

### Parts that a limit refused {#ThreatModelLostParts}

A document that exceeds a limit is still drawn, without the part that the limit refused. That part
can be an element, its attributes or style values, or its animation. The warnings of the parser and
of `Renderer::draw` tell which limit was reached; see [Render-time
warnings](#ParserDiagnosticsRenderTime).

**Inside a mask** the lost part could have hidden something. The mask therefore hides the element
that it is applied to. This also covers what the content of the mask uses, such as gradients,
patterns, clip paths and filters. When the document is within the limits again, the element is back.

**Outside masks** an element stays visible and has the values that it would have without the lost
ones. A lost `fill` rule, for example, leaves the element black, and an element without its animation
stays at its place. The drawing can therefore differ from what the document asks for. Hiding such an
element would lose more content than it protects.

If the lost part belongs to the box of an element, the box can be too small. What the box places can
then be elsewhere:

| What the box places | Result outside masks |
| --- | --- |
| A filter region | The element is drawn with the smaller region. |
| A transform with `transform-box: fill-box` | The element is drawn where the smaller box puts it. |
| A basic shape in the `clip-path` of a `<clipPath>` | The clipped element is drawn with that shape. |
| A gradient or pattern with `objectBoundingBox` units that the content of a `<use>` takes from it with `context-fill` or `context-stroke` | The content is drawn with the paint where the smaller box puts it. |
| The element's own clip path or mask | The element is hidden. |

An element is also hidden if its clip path or mask itself is lost, because either could have hidden
all of it. The same is true if no value of its style could be kept, so that it is not known whether it
had one.

## Refusal and recovery {#ThreatModelRecovery}

A limit violation is an expected error. It must not call `abort`, weaken a later check, leave a
partly applied edit, retain detached work, or replace valid state with invalid state. Sticky budget
objects prevent continued work after refusal. Device loss is terminal for that device. Editor
cancellation and shutdown keep document access closed until workers release borrowed state, discard
stale generations, and preserve the last coherent presentation when no new frame is available.

## Out of scope and assumptions {#ThreatModelOutOfScope}

The following are not v0.8 security boundaries:

- isolation from a malicious process running as the same operating-system user;
- remote or multi-user exposure of local developer tools, including editor-control MCP;
- network, credential, cache, redirect, or tenant policy inside an embedder's resource loader;
- correctness of arbitrary raw shaders supplied by a trusted embedding application;
- browser headers, TLS, driver behavior, code signing, notarization, branch protection, environment
  reviewers, or registry policy that is not present in this repository; and
- security support for historical releases before v1.0.

Out of scope does not mean harmless. It identifies the application, deployment, or platform owner
that must supply the missing control.

## Validation requirements {#ThreatModelValidation}

Security qualification is bound to an exact, clean release-candidate revision. It combines source
review with targeted boundary tests, checked corpora, fuzzing, sanitizers, browser tests, native GPU
validation, package inventory checks, and independent review. A skipped test, unobserved hardware
path, or source-only hypothesis is recorded as needing validation rather than treated as evidence.

At minimum, release qualification covers:

- exact-limit and one-past-limit cases for parser, entity, reference, resource, replay, filter,
  geometry, compositor, and tool budgets;
- malformed image and font metadata plus production-budget decode amplification;
- negative, maximum, and one-past-end GPU sizes and shader indices;
- generated-shader interface and binding agreement, including reserved Metal binding slots;
- cancellation, timeout, device-loss, allocation-refusal, and shutdown state consistency;
- regular-file, symlink, special-file, and path-replacement cases using dummy filesystem objects;
- artifact membership, private-path scanning, dependency identity, provenance, and digest binding;
  and
- Metal API and shader validation on supported hardware for Metal-specific claims.

Security fixes include a regression test that fails on the parent revision and passes on the fixed
candidate. The final review record distinguishes source-established controls, locally observed
results, and deployment or hardware facts that still need owner validation.
