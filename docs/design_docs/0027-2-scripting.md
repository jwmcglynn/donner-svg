# Design: Scripting

**Status:** Draft. In builds with the `scripting` setting, documents run their scripts. The setting is
on by default in modules that depend on Donner, and in the editor.\
**Author:** Claude Opus 5.6\
**Requested by:** Jeff McGlynn\
**Created:** 2026-04-12\
**Tracking issue:** [#1238](https://github.com/jwmcglynn/donner-svg/issues/1238)

## Summary

SVG files can contain `<script>` elements and event attributes such as `onclick`. Without them,
interactive drawings are static. This design adds JavaScript as an optional part of Donner:

- **An event system in C++**, useful without any script: `addEventListener` on elements and
  documents, and pointer, focus and document events sent through `DonnerController`.
- **A script runtime in its own library**, `//donner/script`, which runs JavaScript with
  [QuickJS-NG](https://github.com/quickjs-ng/quickjs) and gives it Donner's public DOM.

Where scripting is built in, a document runs its scripts when it is parsed, as in a browser. An
application can turn that off for each document.

The script runtime sits on top of the public DOM. Only the parser refers to it, and only where
scripting is built in, so a build without scripting contains no JavaScript engine.

Script is hostile input. Limits on memory, time and stack keep a script from using too much of them,
and a script gets no files, network or operating system access. **These limits do not contain a memory
error inside the engine itself.** See [Security](#security-and-privacy).

## Goals

- **Inline scripts and event attributes work** for common interactive drawings: click to reveal,
  hover highlights, dragging, and changing attributes, classes and styles.
- **Nothing to set up.** An application that parses, renders and sends events through
  `DonnerController` gets working scripts without any other call.
- **Events work without scripting.** A C++ program can listen for and send events in a build that has
  no JavaScript engine.
- **A script cannot use unlimited resources.** Each limit in [Limits](#limits) stops the script with a
  diagnostic, and the document can still be rendered and edited.
- **Same input, same result.** A script that stays within its limits produces the same DOM on every
  run, so golden images can cover it. The default clock and random numbers do not depend on the
  computer. Measurements of text can differ between platforms, as they do without scripts.
- **No cost when it is off.** `//donner/svg/renderer:renderer` contains no engine symbols with
  `scripting = False`.

## Non-Goals

- **HTML.** No `innerHTML`, `document.write` or HTML elements.
- **Network, files and storage.** No `fetch`, `XMLHttpRequest`, `WebSocket`, `localStorage` or
  `import` of any kind. A `<script>` with `href` or `xlink:href` is skipped with a warning
  ([#4176](https://github.com/jwmcglynn/donner-svg/issues/4176)).
- **Navigation, windows and dialogs.** No `window` object, `location`, `alert` or frames. A script that
  uses `window` ends with an error.
- **Event handler properties.** `element.onclick = f` only sets a property of the object. Scripts
  use `addEventListener` or the attribute
  ([#4175](https://github.com/jwmcglynn/donner-svg/issues/4175)).
- **Threads.** No workers, `SharedArrayBuffer` or `Atomics`.
- **A complete SVG DOM.** `SVGAnimatedLength` and the other typed attribute objects come after the
  first version. `getAttribute` and `setAttribute` cover the first version.
- **`MutationObserver`, `Range`, `Selection` and Shadow DOM.**
  [#4174](https://github.com/jwmcglynn/donner-svg/issues/4174) covers `MutationObserver`.
- **A just-in-time compiler.** Interpreting is slower, but it needs no executable memory.
- **Running scripts while a user edits a file.** See [Editor](#editor).
- **Scripts in images.** An SVG file that is drawn through `<image>`, `<feImage>` or CSS never runs
  scripts.

## Next Steps

- Measure interactive documents to confirm the default limits.

## Implementation Plan

- [x] Milestone 1: Events in C++
  - [x] Listeners on elements and the document, and dispatch: `event_dispatch_tests`
  - [x] `DonnerController` sends pointer, wheel and focus events
- [x] Milestone 2: The engine behind limits
  - [x] QuickJS-NG from its release archive, pinned by SHA-256, with its license in the notices
  - [x] `ScriptEngine`, a C++ wrapper that owns the runtime and enforces the limits of one run, with
        `script_engine_tests` and `script_engine_fuzzer`
- [x] Milestone 3: `<script>` in the DOM
  - [x] `SVGScriptElement` in every build. It keeps its text and is never rendered:
        `SVGScriptElement_tests.cc` in `svg_core_render_tests`
- [x] Milestone 4: Reading and changing the document from a script
  - [x] Calls into the engine from inside a call, from one thread at a time: `script_engine_tests`
  - [x] `document`, elements, attributes, text and tree changes, with the lifetime rules:
        `script_dom_tests`, `script_lifetime_tests` and `script_concurrency_tests`
  - [x] Selectors, `classList` and `style`: `script_dom_tests`
  - [x] Style sheets and their rules: `script_dom_tests`
  - [x] `script_dom_fuzzer`: random sequences of DOM calls
- [x] Milestone 5: Events in scripts
  - [x] `addEventListener`, `dispatchEvent` and event objects: `script_dom_tests`
  - [x] Timers and animation frames: `script_dom_tests`
  - [x] `focus()`, `blur()` and `activeElement`, which share the focus of the document with
        `DonnerController`: `script_dom_tests`
- [ ] Milestone 6: Running a document's scripts
  - [x] `DocumentScripts` runs `<script>` elements, and `SVGParser` starts it unless
        `Options::runScripts` is false: `document_scripts_tests`
  - [x] Event attributes such as `onclick`: `document_scripts_tests`
  - [x] The `scripting` setting and the `//donner/script:scripting` flag, off inside
        this repository: `script_dependency_audit_test` and `no_script_dependency_audit_test`
  - [x] `--no-scripts` for the `donner-svg` tool: `donner_svg_tool_scripts_tests`
  - [x] Interactive documents look like documents without scripts that show the expected result, on
        tiny-skia and Geode: `interactive_documents_tests_tiny_skia` and `_geode`
  - [ ] Default limits confirmed with measurements of those documents
- [x] Milestone 7: On by default in the Full configuration
  - [x] The [threat model](../threat-model.md) and the [getting started page](../getting_started.md)
        describe scripts, their risk and both ways to turn them off
  - [x] Every place in the editor that parses a file turns scripts off: a rule in
        `check_banned_patterns.py`, with `check_banned_patterns_tests`
  - [x] Preview in the editor, with `async_svg_document_tests` and `editor_shell_tests`
  - [x] The setting `DONNER_SCRIPTING` for CMake: `gen_cmakelists_test`
  - [x] Turn the setting on in the desktop editor
  - [x] Scripts in WebAssembly, where a script that calls itself without end gets an error:
        `script_call_stack_test`, and where a small stack gives a diagnostic:
        `script_stack_size_test`
  - [x] Turn the setting on in the web editor: `wasm_script_dependency_audit_test`, and
        "Preview ends scripts that call without end" in `smoke.spec.ts` for the browsers
  - [x] Turn the setting on in the Full configuration: `extensions_tests`

## Proposed Architecture

```mermaid
flowchart TB
  app["Application or editor preview"]
  parser["//donner/svg/parser"]
  scripts["//donner/script:document_scripts<br/>DocumentScripts, DOM bindings"]
  engine["//donner/script:script_engine<br/>ScriptEngine: limits, clock, seed"]
  qjs["@quickjs-ng"]
  dom["//donner/svg:svg_core<br/>SVGDocument, SVGElement, DonnerController,<br/>DocumentScriptHost interface"]
  events["//donner/svg/components/events<br/>storage of the listeners"]

  app --> parser
  app --> dom
  parser -->|"only with scripting = True"| scripts
  parser --> dom
  scripts --> engine --> qjs
  scripts --> dom --> events
```

The arrows only point down. `//donner/svg`, the target that applications depend on, includes the
parser, so `document_scripts` depends on `svg_core` below it.

This follows the [facade boundary](0076-svg_facade_boundary.md): listeners are stored in the `Registry`
by entity, dispatch is part of the public DOM, and scripting is one more user of the public DOM. The
document knows its scripts only as a `DocumentScriptHost`, a small abstract class in `svg_core`. The
document owns it, passes the time to it, tells it when an event attribute changes, and destroys it.

### Events

Each element with listeners has a component with the event name, the callback and its options.
`DomEvent` follows the [DOM standard](https://dom.spec.whatwg.org/#dispatching-events): capture from
the document to the target, then the target, then bubbling back. `stopPropagation`,
`stopImmediatePropagation`, `preventDefault`, and the `once` and `passive` options work as they do
there.

Two rules keep dispatch safe:

- **The path is fixed before the first callback.** Changing the tree in a callback does not change
  which elements the current event reaches, as in browsers. The path holds `SVGElement` handles, which
  keep their entities alive.
- **No lock is held while a callback runs.** Dispatch reads the listeners of an element under read
  access, releases it, then calls them. A callback can therefore change the document. With
  `ThreadingMode::ConcurrentDom`, sending an event while the thread holds access to the document is an
  error that stops the program, because the callback could otherwise wait for itself.

`DonnerController` turns the actions of a pointer into `pointer*` and `mouse*` events, `wheel`, `click`,
`dblclick` and the focus events, and passes the same events to declarative animations. It remembers
the hovered elements and the pressed buttons, so an application keeps one controller for
each document.

- **`<use>`.** Listeners of a referenced element run for each instance, as
  [SVG 2](https://www.w3.org/TR/SVG2/struct.html#UseEventHandling) requires. Outside of the instance,
  the target is the `<use>` element, and a move inside the instance is not visible. The same applies to
  each `<use>` element inside the content of another one.
- **Focus.** The root element, links and elements with a `tabindex` can take the focus if they are
  rendered. A call to `focus()` only computes the styles of the element and its ancestors, so a script
  that calls it while the document loads does not start to load images or fonts.
- **Not included:** pointer capture ([#4175](https://github.com/jwmcglynn/donner-svg/issues/4175)),
  `contextmenu`, and drag and drop.

A C++ function that is added twice is called twice, because two functions cannot be compared. The
binding for scripts compares the JavaScript functions and ignores the second one, as the DOM does.

### Script runtime

`DocumentScripts` ties one engine to one `SVGDocument`. The parser creates it after the whole file is
parsed, gives it to the document, and then runs the scripts:

```cpp
SVGDocument document = SVGParser::ParseSVG(source, warnings).result();  // Runs the scripts.
controller.dispatchPointerEvent(...);  // Runs script listeners too.
document.setTime(seconds);             // Runs timers and animation frames.

SVGParser::Options options;
options.runScripts = false;            // <script> elements stay in the document and never run.
```

- **When scripts run.** They run in document order at the end of `ParseSVG`, like `defer` in HTML,
  followed by the `load` event at the root element. A browser runs each one during parsing. Because a
  script here can see the entire document, a script that looks for a later element finds it here and
  does not find it in a browser. Images and fonts are not loaded yet when `load` is sent.
- **Which scripts run.** `<script>` elements with a JavaScript `type` or none. `type="module"` is
  skipped with a warning, and any other type is data. Only text directly in the element counts, so a
  `<script>` inside another one is a script of its own. A `<script>` that is added after parsing does
  not run.
- **Event attributes.** An attribute such as `onclick` is looked up when an event reaches its element,
  and its text is compiled then. Copies made by `cloneNode`, changed attributes and source edits
  therefore need no special treatment. The attribute runs before the other listeners of its element
  that are not capturing. In HTML, it keeps the place among them that it had when it was set. The
  handler can call the event `evt`, as SVG does, or `event`, as HTML does. As in HTML, a name stands
  for a property of the element, then of the document, and then for a global variable. If the handler
  returns `false`, the default action is prevented. Only a fixed list of pointer, mouse, `wheel`,
  keyboard, focus and `load` events has such an attribute. The application sends keyboard events and
  `contextmenu` itself. With the parser option `disableUserAttributes`, these attributes are not kept
  and therefore do not run.
- **Which documents run scripts.** Those that `ParseSVG` or `ParseXMLDocument` creates with
  `runScripts`, which is on by default, and with `ProcessingMode::DynamicInteractive`. The engine is
  created only there, and only if the file has a `<script>` or an event attribute. An event attribute
  that a C++ program sets on any other document stays an attribute and never runs.
- **Which never do.** The secure modes that Donner uses for images, as
  [SVG Integration](https://www.w3.org/TR/svg-integration/) requires. An application can supply its
  own `svgParseCallback` for images, which might parse with the default options. While Donner calls it,
  neither function runs scripts on that thread. An application that parses images on another
  thread has to set `runScripts` to false, which the documentation of the callback says.
- **Time.** Timers and `requestAnimationFrame` run only in `setTime`, on the document's clock. Donner
  starts no thread and no timer of its own. One call of `setTime` runs each function at most once,
  however far the time moved, and functions that are added meanwhile wait for the next call. Timers
  run first, then animation frames. Moving the time back runs animation frames, but no timer: a timer
  waits until its time is reached again.
- **Promises.** Their callbacks run at the end of the outermost call. In one call of `setTime`, they
  run after each timer and each animation frame, as in browsers.
- **Date and random numbers.** By default, `Date` starts in 1970 and follows the document's clock, and
  `Math.random` always gives the same sequence. The application can supply a real clock and a seed.
- **Errors.** An exception ends that script or listener, and the next one runs. During parsing, errors
  go to the `ParseWarningSink`. Later ones are kept for `SVGDocument::takeScriptDiagnostics`, at most
  100 of them, followed by the number that was dropped. The error that ended all scripts of the
  document is never dropped. `ParseDiagnostic::kind` says if an error is that one, or if only one script
  failed. The text of an exception is controlled by the script, so an application must not trust it.

### Calls from inside a call

A script can change an attribute, send an event, and so run a listener that is also a script. The
engine therefore supports calls inside a call, with these rules:

- **One thread at a time.** With `ThreadingMode::ConcurrentDom`, a second thread that sends an event
  waits until the first one leaves the engine. A thread never waits for the engine while it holds
  access to the document, so scripts of one document cannot block each other forever. A C++ listener
  still can: if it waits for another thread, or sends an event to a second document, that thread or
  document must not wait for this one. The documentation of `addEventListener` says so.
- **`setTime` while the thread holds access to the document** changes the time, but runs no timer or
  animation frame, and reports a diagnostic. They run at the next call without access. Whether a call
  is allowed must not depend on what the file contains, so it does not stop the program. Only
  `ThreadingMode::ConcurrentDom` has this rule, because Donner does not record access in the default
  mode, where nothing can block.
- **One limit for the outermost call.** Calls inside it share its time, stack and promise callbacks.
  An event from the application makes one outermost call for each script listener. These calls share
  one limit too, except for the stack.
- **The engine is destroyed only when the outermost call returns.** Once a limit is recorded, the
  bindings refuse every call, the engine ends the script at its next check, and every function of the
  engine that is still active returns first.
- **The stack is measured from the outermost call.** The thread needs at least 512 KiB of stack.
- **Too little stack in WebAssembly stops the scripts, not the program.** Emscripten gives a module
  64 KiB, and nothing there detects an overflow. So each outermost call checks the free stack. With less
  than 256 KiB, no script of the document runs from then on, and one diagnostic names `-sSTACK_SIZE`:
  `script_stack_size_test`. The minimum is twice the default stack limit, because the engine gets at
  most half of the free stack and leaves the rest to the functions that scripts call. Of the
  512 KiB that a thread should have, the application can use the other 256 KiB before it calls Donner.
- **WebAssembly has a second stack.** The engine measures the stack in linear memory. The browser keeps
  another one for the calls, which nothing in the module can measure, and it stops the module if that
  one overflows. The parser of the engine needs up to 16 times as much of it. So the engine is
  compiled there with a compiler option that reports each function that starts and ends, and each
  active function counts as more stack (`QuickJsCallStack.cc`). A call from the engine into Donner
  counts as a whole, with enough for the functions of Donner that lead back to a script, such as those
  that send an event. It does not start if too little stack is left for it: the script gets the same
  `RangeError` as for its own calls. All functions of Donner that can lead back to a script pass
  through `DomCall::Run`, which does this in WebAssembly only.
  The values are calculated from the compiled module and from the source code of browsers, so that
  twice the limit fits into the smallest stack that a worker gets. A simple function can call itself
  about 75 times in the web editor. Function expressions that are called at once can be nested about
  14 times, and calls that go through Donner, such as events that send events, only about 5 times.
  **Scripts that need more run in a native application, but not in the web editor.** One limit applies
  to all browsers. `script_call_stack_test` runs scripts that call without end in many ways, and checks
  how deep scripts can go. `script-call-stack.spec.ts` runs some of them in Chromium, Firefox and WebKit
  with twice the limit. It also goes on until the browser stops the module, and fails if that happens at
  less than twice the depth that the limit allows. The engine is always compiled with `-Oz` there,
  because the count depends on which functions are inlined. Functions of Donner that call no script,
  such as those for the layout, can need more than a call into Donner counts for. They use the stack
  that the limit leaves free. They need more in a build without optimization, which is not tested
  ([#4177](https://github.com/jwmcglynn/donner-svg/issues/4177)).
- **A script cannot suspend its thread.** The web editor's fallback for browsers without JSPI is linked
  with Asyncify, which makes functions much larger. Most of the engine is left out of that, so a wait
  for the browser inside a script could not continue. `ScopedNoSuspend` ends the program at each
  `ScopedSuspendPoint` inside a script: `base_tests`. Code that suspends has to use the latter.

### Lifetime

The document owns `DocumentScripts`, which owns the engine. Nothing in the engine may own the document,
or none of them would ever be freed. An `SVGElement` does own its document, so the bindings do not store
one:

- **A table in C++ holds the nodes.** Each JavaScript object for an element contains only a pointer to
  its entry in that table. An entry keeps the node alive, as an `SVGElement` does, but not the document. Destroying
  the engine clears the table, so nothing depends on finalizers of JavaScript objects.
- **One element always gives the same object**, so `===` works and properties that a script adds stay.
  The table keeps the object for as long as the element is in the document. After that, it exists only
  while the script refers to it or to another element of the same removed tree: the objects of a removed
  tree refer to each other, and the garbage collector sees that. If C++ code holds an element of a
  removed tree, for example the path of an event that is being sent, the table keeps the objects of
  that tree. `NodeExternalRefState` already counts such handles.
- **The object of an element owns its listeners.** The `Registry` stores only a number. In
  `el.addEventListener("click", () => el.remove())`, the function refers to the object and the object
  to the function. Because both references are inside the engine, its garbage collector can free them
  after the element is removed.
- **Destroying a listener never enters the engine.** It can happen on any thread while the document is
  locked, and also after the engine is gone. The callback in the `Registry` therefore owns only the
  number, which is never used again, and a pointer that is null after the engine is gone.
- **The object of an event does not own the event.** All listeners of an event get the same object. A
  script can keep it, and it then shows the values that it had when the last listener ran.
- **A limit counts only what is still in use.** Before a limit on elements, texts or listeners counts as
  reached, the bindings collect garbage. A script that creates and removes elements in one long loop
  therefore stays within the limits.
- **`classList`, `relList`, `style` and `className` belong to the object of their element.** So do
  lengths such as `rect.width`. They keep it alive, and it keeps them, so they stay the same objects
  as well.
- **A style sheet, its rules and its element keep each other.** The text of a rule is in the memory of
  the engine, so the memory limit counts it. A rule that was deleted, or a sheet that its element does
  not use any more, stays usable and changes nothing in the document.
- **Order of destruction.** The document destroys its `DocumentScripts` first, then the `Registry`.
  Sending an event and `setTime` hold a handle to the document, so a script that causes the
  application to release the last one does not destroy the engine that it runs in.

### DOM bindings

Bindings are plain C++ functions listed in one table per interface: name, getter, setter or function,
and argument count. The table is written by hand. Donner's DOM already has the C++ methods, so most
entries only convert arguments, and Donner's compilers do not all support C++26 reflection.

The object of an element has the class that the specifications give it, such as `SVGPathElement`,
with the shared classes above it, such as `SVGGeometryElement`. An element that Donner does not know
is an `SVGElement`. `DomElementClasses.cc` has the table; it does not compile if an element type has
no class.

`className`, `href`, `pathLength`, `viewBox` and lengths such as `rect.width` are objects that show
an attribute. They store the element and the name of the attribute, but no value. Reading parses the
attribute, and writing sets it, so the objects always match the document. As SVG 2 says, `animVal`
shows the same value as `baseVal`. It is read-only, except for the rectangle of `viewBox`. A
percentage in `startOffset` refers to the viewport there, as for all lengths, and not to the path as
in the layout.

The sheet of a `<style>` element has one object for each rule, with the text of the rule. When a script
changes a rule, `SVGStyleElement::setRules` parses the whole sheet again. As in CSSOM, the text of the
element stays the same, so the change is not saved with the document. When the text changes, the
element gets a new sheet.

Every change goes through the public DOM (`setAttribute`, `insertBefore` and so on), exactly as if a
C++ program had made it. Style, layout and source updates follow from that. A `DomError` becomes a
JavaScript exception. A function that needs layout, such as `getBBox()`, brings the layout up to date
first, as it does in C++; see [the lifetime of elements](../dom_element_lifetime.md).

Scripts see some differences from a browser:

- Lists of elements, such as `children` and the result of `getElementsByTagName`, are arrays that do
  not change with the document ([#4174](https://github.com/jwmcglynn/donner-svg/issues/4174)).
- Text and comments are not nodes. `textContent` reads and writes the text of an element
  ([#4174](https://github.com/jwmcglynn/donner-svg/issues/4174)).
- `getPathData()` returns plain objects, and there is no `SVGPathSegment`
  ([#4191](https://github.com/jwmcglynn/donner-svg/issues/4191)). Like browsers, it reads the `d`
  attribute and not the CSS property, and `setPathData()` writes the segments before the first
  invalid one. Coordinates have the type `double`, so they are not rounded to `float`.
- `createElementNS` creates only elements in the SVG namespace, and there is no `createElement`
  ([#4174](https://github.com/jwmcglynn/donner-svg/issues/4174)). An attribute in a namespace needs
  a name with a prefix.
- `style` keeps shorthand properties such as `font` as one declaration, and shows the names of the
  CSS properties that Donner supports. Most values have the same text as in browsers; the others
  stay as the script wrote them. Properties that Donner does not know are kept.
- `CSS` has only `supports()`. It is stricter than `@supports` in a style sheet, which does not look
  for errors in the value of a custom property and accepts some properties without a value.
- `cssRules`, `media` and `document.styleSheets` are arrays. Only `cssRules` changes with the sheet,
  and a script that changes the array itself does not change the sheet. `media` cannot be changed
  ([#4190](https://github.com/jwmcglynn/donner-svg/issues/4190)).
- Rules inside a rule, such as those of `@media`, are only in its `cssText`. So are declarations of
  a style rule that come after a rule inside it
  ([#4190](https://github.com/jwmcglynn/donner-svg/issues/4190)).
- Each change of a rule counts the text of the whole sheet as written. A change after which the
  sheet is larger than the parser allows throws an `OperationError`. The sheet is written with few
  spaces, but it can become a little longer than the original.
- `cssRules` can have rules that Donner ignores: a rule with a namespace prefix that the sheet does not
  declare, an `@supports` rule with an invalid condition, and an `@layer` rule with an invalid name.
  `@import` and `@namespace` rules after them are not in `cssRules`, and stop applying when a script
  changes the sheet.
- The sheet of an `@import` rule has no `cssRules`, `insertRule` or `deleteRule`. They throw a
  `SecurityError`, as for a sheet from another origin
  ([#4190](https://github.com/jwmcglynn/donner-svg/issues/4190)).
- `document.styleSheets` has only the sheets of `<style>` elements, not those of
  `<?xml-stylesheet?>` ([#4190](https://github.com/jwmcglynn/donner-svg/issues/4190)). A `<style>`
  element that a script removes and inserts again keeps the rules that the script changed.
- Inserting an element can change its prefix or add an `xmlns` attribute to it, so that it stays in
  the SVG namespace when the document is saved.
- Promise callbacks of a listener run after the listener. `preventDefault` has no effect there on an
  event from the application.
- Events have no `timeStamp`, `composedPath` or constants such as `Event.AT_TARGET`
  ([#4175](https://github.com/jwmcglynn/donner-svg/issues/4175)).
- After `#x in object`, the engine accepts no other operator of the same level, such as `in` or `<`,
  without parentheses.
- `document.activeElement` stays the same when its element is hidden or loses its `tabindex` or `href`.
- `classList` and `relList` have no `forEach` and no iterator.
- `Object.preventExtensions()` accepts `classList` and `relList`, and `Object.keys()` lists their indexes
  after other properties.
- `URL` has no `searchParams` and no object URLs. A URL whose host name is not ASCII is not valid,
  because Donner has no tables for IDNA
  ([#4193](https://github.com/jwmcglynn/donner-svg/issues/4193)). The same applies to the links in
  `a` elements.
- A relative link in a document without a URL, or with a relative one, is not valid. Its
  `protocol` is `:` and its other parts are empty, also the `hash` of `#name`.
- After a script sets `protocol` to `file` on a URL or link with the host `localhost`, `host` is
  empty. Donner keeps only the text of the URL, and the parser removes this host from `file:` URLs.
- An element that was removed or copied uses the namespace prefixes of the root element, if it does not
  declare its own. `setAttributeNS` can add an `xmlns:` attribute, and refuses a prefix that already
  stands for another namespace.

Scripts change the text of a `source::SourceView` of the document as well. An application that saves
the user's file has to parse it with `runScripts = false`, or it saves what the scripts made of it.

### Editor

Scripting is built into the editor, but the editor parses the document that the user is editing with
`runScripts = false`. Otherwise a script would change the user's file, and undo would have to replay
it.

Preview runs the scripts in a copy of the document that is thrown away afterwards.
`AsyncSVGDocument::startPreview` parses the source again with `PreviewCopyParseOptions`, and keeps the
copy only if it has scripts. `AsyncSVGDocument::presentedDocument` is then the copy, and only the
canvas uses it: saving, undo, the source and the panels stay with the user's document. Starting and
ending the copy change the document generation, so that results for the other document are
dropped. Pointer events go through `DonnerController`, to the element that was at the position in the
frame that the user saw. The frame has a text in the whole box around its glyphs, by the properties of
the `<text>` itself. If one of its characters is there now, the events go to the element of that
character, and otherwise to the `<text>`. So a gap between two lines of text covers what is below it,
in contrast to other events, and a `<tspan>` that turns `pointer-events` on in a text without them
gets no events. Preview sends the left mouse button and the keys that are held with it, but no other
button, no wheel and no keyboard events. Seeking back in Preview does not undo what
scripts did, and runs only their animation frames. Starting Preview again starts the scripts again.

The bar with the playback controls shows the last error of a script. If all scripts stopped, it shows
why instead, and how to start them again. `AsyncSVGDocument::previewScriptError` has this error, also
if the scripts could not start and there is no copy.

The editor calls the parser in several places. All of them use the options from
`EditorParseOptions()`, which turns scripts off, or those for the copy. The lint check fails if a
source file in `donner/editor` calls `ParseSVG` or `ParseXMLDocument` without them.

The command-line tool `donner-svg` runs scripts if it is built with scripting, because its image should
look like a browser's. `--no-scripts` turns them off. A PNG shows the document after its `load` event.
Timers and animation frames run for `--gif`, which sets a time for each frame, and for `--preview`
in a terminal or with `--end`, which draws a frame when a timer is due.

## Limits

Defaults are starting points. Milestone 6 confirms them with measurements of real documents, and an
application can change them.

| Limit                                        |    Default | Counts                                     | Enforced by              |
| -------------------------------------------- | ---------: | ------------------------------------------ | ------------------------ |
| JavaScript memory                            |     16 MiB | Memory in use, engine included             | The allocator we supply  |
| Native stack, in WebAssembly 128 KiB         |    256 KiB | The outermost call and all calls inside it | The engine               |
| Time for one script, input or `setTime` call |     100 ms | All its events, timers and nested calls    | The engine               |
| Pauses that do not count for it              |        1 s | All calls together, comes back slowly      | The engine               |
| Time to load the document's scripts          |        1 s | All `<script>` elements together           | A deadline               |
| Length of one script                         |      1 MiB | One `<script>` element or event attribute  | Checked before compiling |
| Pending promise jobs                         |     10,000 | For one script, input or `setTime` call    | The wrapper              |
| Elements and texts created by scripts        |     20,000 | Those that exist at the same time          | The bindings             |
| Text and attribute bytes written by scripts  |     16 MiB | For one script, input or `setTime` call    | The bindings             |
| Text and attributes added by scripts         |     16 MiB | Those that exist at the same time          | The bindings             |
| Copies of arguments in C++                   |     16 MiB | All calls that are active                  | The bindings             |
| Listeners and pending timers                 | 4,096 each | Those that exist at the same time          | The bindings             |

One input is one call of `DonnerController`, such as a pointer that moves. All events that it sends share
the limits of one call. So do all listeners of an event that the application sends itself.

The engine checks the time while it runs. Upstream does so only in loops and calls. Most of its
built-in functions never do, so a single call such as
`Array.prototype.reverse.call({length: 2 ** 53 - 1})` would run for years. Donner's build counts
every instruction, adds checks to the built-in functions that loop over arrays, search text, sort or
parse, and limits integers to 65,536 bits. A script can run somewhat longer than its limit, but not
without end. The bindings check it after every call, because their work happens in C++. A search by
name or class and the measuring before a copy check it on the way. A few calls run to their end first:
one selector query, one copy, one move of an element with everything in it, or one new text. The
limits on the document, on new elements and on
written text bound their size.

A pause of the computer does not stop a script. Of the time between two checks, which are normally far
closer together, at most 10 ms count. But a slow DOM function looks like a pause, and a script could
call some at each timer step and stay just below the limit. So what does not count is limited to 1 s
for the whole document, and comes back by 10 ms for each second. When it is used up, all real time
counts. One pause of more than about 1.1 s therefore stops the scripts. An endless script runs for
100 ms if the checks are close together, and for up to 1.1 s and its last call if not.

The limit for loading is checked before each script. The last script and the `load` event can each add
the time for one script. This limit is real time on purpose, because it bounds how long a file takes to
open. A pause there skips the scripts that are left, with a warning, and stops none that ran.

The limits for promise jobs and written text count for one script, input or `setTime` call as well.
The limits for elements and text count what exists at the same time, so a script cannot make the
document larger and larger with each input.

The binding limits are needed because the DOM lives outside JavaScript memory: a short loop that
creates elements uses almost none of the engine's 16 MiB. Text that a script compiles with `eval` counts
as JavaScript memory.

A time limit depends on the speed of the computer. Tests that need the same result everywhere set a
limit on the number of engine checks instead.

What happens at a limit depends on the kind:

- **Length of a script:** the script does not run. Nothing went wrong in the engine, so the others run.
- **Stack:** the script gets a `RangeError` that it can handle, as in browsers. Other scripts go on. This
  also ends a listener that sends its own event again without end. If the limit is reached where a
  listener starts, the error is reported, like every exception of a listener, and the script that sent
  the event does not get it.
- **Time to load:** the remaining `<script>` elements do not run. Listeners, event attributes and timers
  still do.
- **Everything else ends scripting for that document**, also too little free stack in WebAssembly. The
  engine is destroyed when the outermost call returns, its listeners are removed and a diagnostic names
  the limit. The changes already made to the document stay.

Running out of memory needs care. If a small request for memory fails, many functions of the engine
read or write outside of a buffer. The allocator therefore grants requests that go past the limit, and
makes the engine check its limits at the next opportunity. That check ends the script in a way that it
cannot catch.

The allocator refuses only a new block that alone is larger than the limit, for example for a very long
string. The script gets an exception then, and the next check ends it too. A block that grows in small
steps is never refused, because the engine's compiler does not check each step. Long text therefore
checks the limits itself each time that it grows.

Until the next check, the engine can use more than its limit, because one call of a built-in function
can create a few very long strings. The largest use measured is 3.4 times the limit, in more than 450
scripts that were written to find it. This is a measurement and not a guarantee.

The tests of `ScriptHeap` check which requests succeed. `ScriptMemoryLimitAnywhereTest` lets scripts
reach the memory limit at many different points, and `TheTimeLimitCanEndTheParserAnywhere` does so for
the time limit. Both also run with AddressSanitizer. The wrapper does not ask the engine to clean up
after a limit. It releases all of the engine's memory at once.

## Security and Privacy

```mermaid
flowchart LR
  file["SVG file<br/>untrusted"] --> parser["SVG parser"]
  parser -->|"script text"| engine["Engine<br/>untrusted code runs here"]
  engine -->|"binding calls<br/>arguments are untrusted"| bindings["DOM bindings<br/>checks and limits"]
  bindings --> dom["Public DOM"]
```

**What a script can do:** read and change its own document, and use the resources in the table above.

**What a script cannot reach**, because no such function exists in its environment:

- Files, network, processes and environment variables. `quickjs-libc.c`, which provides these, is not
  compiled.
- The system clock, time zone and random numbers, unless the application supplies them. The wrapper
  passes its own functions to `JS_NewRuntime3`, so the engine does not call the operating system.
- Other documents. Each document has its own engine.
- Modules. No module loader is set, so every import fails.
- Bytecode. The wrapper never calls `JS_ReadObject`, which upstream documents as unsafe for untrusted
  data.

**What this does not protect against: a memory error in the engine.** The engine is a large C program
that runs in the application's process. Its
[published advisories](https://github.com/quickjs-ng/quickjs/security/advisories) from 2026 include
several high-severity memory errors and a critical one that allowed native code to run
([GHSA-m53g-qx47-3h38](https://github.com/quickjs-ng/quickjs/security/advisories/GHSA-m53g-qx47-3h38)).
That one, and
[GHSA-r6vf-p8wr-4vg9](https://github.com/quickjs-ng/quickjs/security/advisories/GHSA-r6vf-p8wr-4vg9),
are in the core of `Array`, which cannot be left out. The project no longer accepts private reports, so
a new problem can be public before a fix exists.

Because scripts run by default, every application that uses the Full configuration and opens files
from strangers takes this risk. The getting started page and the [threat model](../threat-model.md)
say so, and name both ways out: `scripting = False` removes the engine, and `runScripts = false` keeps
it from starting for a document. Running the engine in a separate process, as planned for the
[editor](0079-editor_sandbox_ipc.md), is the stronger protection.

Four measures reduce the risk:

- **Fewer built-ins.** The wrapper starts from an empty environment and adds only the core objects,
  `Date`, `RegExp`, `JSON`, `Map`, `Set` and `Promise`. It leaves out `Proxy`, typed arrays,
  `ArrayBuffer`, `SharedArrayBuffer`, `Atomics` and `WeakRef`, where many of the published errors are.
  `eval` and `Function` stay: they give a script no access that it does not already have.
- **Stopping at the first exceeded limit**, as described above.
- **No engine without a script.** A document that has no `<script>` element and no event attribute
  never creates an engine.
- **Fast updates.** The engine is pinned to a release, with five patches that each update has to carry
  over: one for the time limit, two that let the parser use less stack for nested expressions, one that
  makes it keep the error of a limit, and one that helps to count the active calls in WebAssembly. Its
  release notes and issue tracker are checked for memory errors before each Donner release.

A script can set an address, for example of an image. If the application has a resource loader, Donner
asks it for that address, as for one in the file. The loader decides what may be loaded.

Callback arguments are untrusted. A binding checks the type and number of its arguments, and it
converts strings and numbers before it reads the document, because converting an object can call back
into the script.

The engine reports errors as return values. It does not use `longjmp`, so no C++ destructor is
skipped. It calls `abort()` for internal errors it considers impossible. A script that reached one would
end the application, which is an accepted risk; `script_engine_fuzzer` looks for such scripts.

## Testing and Validation

| Claim                                                                                                                                     | Test                                                                                                                           |
| ----------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ |
| Dispatch order, removal and tree changes follow the DOM standard, with and without threads                                                | `event_dispatch_tests`, also under ThreadSanitizer                                                                             |
| Each limit of one run stops the script and reports itself, also if the script catches the exception                                       | `script_engine_tests`, one test per limit                                                                                      |
| A pause does not stop a script, and slow functions cannot use that again and again                                                        | `ScriptPauseTest` in `script_engine_tests`                                                                                     |
| Long built-in calls, text searches, sorting and parsing reach the time limit                                                              | `ScriptBuiltInTimeTest` in `script_engine_tests`                                                                               |
| Each limit of the bindings does so too, and leaves the document usable                                                                    | `script_dom_tests`                                                                                                             |
| A limit that is reached inside a nested call ends the engine only when the outermost call returns                                         | `script_engine_tests`                                                                                                          |
| The parser keeps the error of a limit that it reaches while it looks ahead                                                                | `ScriptParserStopTest` in `script_engine_tests`                                                                                |
| The patched parser groups operators, evaluates operands and reports errors as before                                                      | `script_expression_tests`                                                                                                      |
| The document is freed although a script keeps elements and listeners in global variables                                                  | `script_lifetime_tests`                                                                                                        |
| An event reaches the script listeners of an element that is removed while the event is sent                                               | `script_dom_tests`                                                                                                             |
| Creating, listening to and removing elements again and again, also in one call, stays within the limits                                   | `script_dom_tests`                                                                                                             |
| A listener can be destroyed after the engine                                                                                              | `script_lifetime_tests` with AddressSanitizer                                                                                  |
| One element always gives the same object, also in a removed tree                                                                          | `script_dom_tests`                                                                                                             |
| Releasing the last handle in a callback, and removing an element that a script holds, are safe                                            | `script_lifetime_tests` with AddressSanitizer                                                                                  |
| Two threads that send events to scripts, or remove elements with script listeners, do not race or block each other                        | `script_concurrency_tests` with ThreadSanitizer                                                                                |
| The same script gives the same document twice                                                                                             | `document_scripts_tests`                                                                                                       |
| A script cannot find any function outside the allowed list                                                                                | `script_globals_tests` walks all properties that are reachable from the global object and compares them with a checked-in list |
| `runScripts = false`, images, and images from an application's own callback never start an engine, with `ParseSVG` and `ParseXMLDocument` | `document_scripts_tests`                                                                                                       |
| A document without a script or event attribute never creates an engine                                                                    | `document_scripts_tests`                                                                                                       |
| After an exception, the next script or listener runs                                                                                      | `document_scripts_tests`                                                                                                       |
| Event attributes run before other listeners, also in copies, and `evt` and `event` both work                                              | `document_scripts_tests`                                                                                                       |
| With `ConcurrentDom`, `setTime` while the thread holds access runs no script and does not stop the program                                | `document_scripts_tests`                                                                                                       |
| A script with `href`, a module, and a script added later do not run                                                                       | `document_scripts_tests`                                                                                                       |
| Timers follow the rules for repeats and for time that moves back                                                                          | `script_dom_tests`                                                                                                             |
| The editor never runs scripts of the file that is being edited                                                                            | A rule in `check_banned_patterns.py`, which the lint check runs                                                                |
| `donner-svg --no-scripts` runs none                                                                                                       | `donner_svg_tool_scripts_tests`                                                                                                |
| A script that calls itself without end in WebAssembly gets an error, in Node, Chrome, Firefox and WebKit                                  | `script_call_stack_test`, and "Preview ends scripts that call without end" in `smoke.spec.ts`                                  |
| A WebAssembly thread with too little stack runs no script, says so once, and the next document renders                                    | `script_stack_size_test`                                                                                                       |
| No engine code without the setting                                                                                                        | `script_dependency_audit_test` and `no_script_dependency_audit_test`                                                           |
| Core libraries do not depend on scripting                                                                                                 | `svg_systems_facade_boundary_audit_test`, which forbids `//donner/script`                                                       |
| No crash, leak or hang for any script                                                                                                     | `script_engine_fuzzer` and `script_dom_fuzzer` with AddressSanitizer                                                           |
| Interactive documents look right                                                                                                          | `interactive_documents_tests_tiny_skia` and `_geode`                                                                           |

`script_dom_fuzzer` also checks after each run that no element is left that cannot be reached from the
root.

## Dependencies

**QuickJS-NG 0.19.0**, MIT license. `MODULE.bazel` fetches the release tag's source archive by its
SHA-256, and `third_party/BUILD.quickjs` compiles four files: `quickjs.c`, `libregexp.c`,
`libunicode.c` and `dtoa.c`. The registry has a module, but only for older releases. A module that
depends on Donner does not fetch the archive if scripting is off.

## Configuration

| Configuration                                | Scripting                        |
| -------------------------------------------- | -------------------------------- |
| `donner.configure()`, the Full configuration | On                               |
| `donner.tiny()`                              | Off                              |
| Desktop and web editor                       | On, but only the preview runs it |

[Issue #3855](https://github.com/jwmcglynn/donner-svg/issues/3855) tracks these settings.
`scripting = False` in `MODULE.bazel` or `--@donner//donner/script:scripting=false` turns it off. The
event system and `Options::runScripts` are always present; without the engine, the option has no
effect. In the CMake build, `DONNER_SCRIPTING` is the setting, and `OFF` is its default. It cannot be
combined with Emscripten.

Turning the setting off is also the way back if scripting causes problems: no other library changes.

## Alternatives Considered

- **QuickJS by Fabrice Bellard.** The two projects share their origin. QuickJS-NG makes tagged
  releases more often, and version 0.19.0 lets the host replace the clock, time zone and random source.
- **Duktape.** Smaller, but it lacks language features that current scripts use, such as arrow functions
  and classes.
- **JerryScript.** Smaller, and it has these features, but almost four years passed between its last two
  releases. An engine that runs untrusted code needs fixes sooner.
- **V8 or SpiderMonkey.** Many times larger than Donner.
- **An interface compiler with C++26 reflection.** Not all compilers that Donner supports have it. A
  hand-written table is enough for the first version, and generated tables could replace it later.
- **An application that must turn scripts on for each document.** Safer for applications that only
  want a picture. But a file would then look different in Donner than in a browser until the
  application's author found the setting. Leaving scripting out of the build is the safe choice for
  such an application, and Donner Tiny does so by default.
- **Continuing after a limit is exceeded.** Kinder to a script with one slow handler, but it depends on
  the engine's least tested code.

## Open Questions

- **Is 512 KiB of stack enough on every platform?** In an optimized build for x86-64 Linux, scripts that
  call themselves without end, also through DOM functions, use at most 295 KiB. Other platforms are not
  measured.
- **Is the limit in WebAssembly low enough for Safari on iPhone and iPad?** It is not tested there, and
  may have less stack than the browsers in which `script-call-stack.spec.ts` runs.

## Future Work

- [ ] Scripts from `href` and `xlink:href`, loaded through the application's resource loader
  ([#4176](https://github.com/jwmcglynn/donner-svg/issues/4176))
- [ ] `<script>` elements that are added after parsing
  ([#4176](https://github.com/jwmcglynn/donner-svg/issues/4176))
- [ ] Pointer capture ([#4175](https://github.com/jwmcglynn/donner-svg/issues/4175))
- [ ] More typed attribute objects, such as `SVGAnimatedEnumeration`, `SVGTransformList` and
  `SVGPoint` ([#4192](https://github.com/jwmcglynn/donner-svg/issues/4192))
- [ ] Events for the start, end and repeat of animations
- [ ] `MutationObserver` ([#4174](https://github.com/jwmcglynn/donner-svg/issues/4174))
- [ ] The engine in a separate process
