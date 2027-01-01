# Photoshop Import {#PhotoshopImport}

\tableofcontents

## Overview

The editor opens Adobe Photoshop files (`.psd`) as editable SVG documents. The code is in
`//donner/editor/psd_import` and is visible only inside `//donner/editor`; the engine and Donner Tiny
do not depend on it. The native editor imports through File -> Open and drag and drop, the browser
editor through its file picker.

Guarantees callers can rely on:

- **The source file stays as it is.** An imported `.psd` never becomes the Save target.
  `//donner/editor/tests:editor_import_dispatch_tests` and
  `//donner/editor/wasm/tests:browser_file_dialogs_test` enforce this.
- **The result is complete or an error.** The import never returns a cut-off SVG. What it cannot
  express as SVG gives a warning. `//donner/editor/psd_import:psd_import_tests` enforces this.

## What Is Imported

- PSD version 1 in RGB, Grayscale and CMYK with 8 or 16 bits per channel, converted to sRGB. Other
  color modes, 1-bit and 32-bit files, and the large document format (`.psb`) give an error.
- Groups, layer names, visibility, opacity, blend modes, clipping masks, vector masks and user masks.
- Shape layers with solid and gradient fills and strokes, pixel layers as embedded PNG images, and
  basic text.
- Drop Shadow, Outer Glow, Inner Shadow, Inner Glow, Color Overlay, Gradient Overlay and Stroke as
  SVG filters. Other effects give a warning.

Color profiles are not applied; a file with one gives a warning. Adjustment layers and pattern fills
have no SVG equivalent in the import.

## The Flat Picture

A `.psd` file also holds one flat picture of the whole document. The import reads its color and alpha
planes and uses it for a file without layers, and for a file with layers in these cases:

| Case | Warning |
| ---- | ------- |
| The layers or the blocks around them cannot be read, or the groups are nested too deep. | `unreadable_layers` |
| A visible layer or its mask is too large to embed, or all images together are. | `omitted_layers` |
| The SVG of the layers would be too large. | `oversized_layers` |

A 16-bit file also uses it, with `omitted_layers`, if a visible layer is an adjustment layer or a
pattern fill. An 8-bit file leaves out only that layer, so that the others can be edited.

Photoshop can save a placeholder as the flat picture, if the option to maximize compatibility is off.
Image resource 1057 says so, and the import then does not use that picture for a file with layers.

If the flat picture cannot be used, because it is a placeholder, is damaged, has more pixels than
`maxRasterEmbedPixels` or needs more than `maxTotalRasterEmbedBytes` as a PNG, the import leaves out
the layers that are too large, with a warning. In the other cases it returns the error of the layers.
A file without layers whose flat picture is too large gives an SVG without it and a warning. The flat
picture starts after the layer section. If the length of that section is damaged, the import does not
search for the picture and returns an error.

Photoshop keeps the layers of 16-bit files in the global `Lr16` block. A negative layer count there,
or in the layer section, means that the flat picture has transparency. The import reads the count
even if the layers are too large to read. If damage hides the count and the picture has a channel
after its colors, the import returns the error of the layers.

## Architecture Snapshot

1. `EditorImportDispatch` recognizes the format by the first bytes and the file name.
2. `PsdParser` reads the header, the image resources, the layers and the flat picture through the
   bounds-checked `PsdReader`. `PsdDescriptor`, `PsdPath` and `PsdEffects` read fills, strokes, text,
   paths and layer effects. `PsdCompression` decodes raw, PackBits and ZIP channels.
3. `PsdSvgConverter` builds the layer tree, from the bottom layer to the top one, and writes the SVG.
   Layer names become unique XML ids; `data-name` keeps the original name.

## API Surface

`ImportPsdToSvg()` in `PsdImporter.h` takes the bytes of a file and returns the SVG, its size and the
warnings, or an error with a code, a byte offset and a message. `PsdImportOptions` holds the limits
and three switches for raster layers, text layers and global paths. `BrowserPsdImportLimits()` returns
the lower limits of the browser editor.

## Security and Safety

Every byte of the input is untrusted. `PsdImportLimits` bounds sizes, counts, nesting, decoded bytes
and the output; the values are in `PsdImporter.h`. Arithmetic on sizes checks for overflow before an
allocation. All names and texts go through the XML escape functions of `//donner/base/xml`. The import
reads no other files, opens no connections and runs no scripts.
`//donner/editor/psd_import:psd_import_fuzzer` exercises the parser and the converter with lower
limits.

## Testing and Observability

- `//donner/editor/psd_import:psd_import_tests` builds its files in memory and checks the SVG, the
  pixels, the warnings and the errors.
- `//donner/editor/tests:editor_import_dispatch_tests` checks format detection.
- `//donner/editor/wasm/tests:browser_file_dialogs_test` checks the file picker of the browser editor.
