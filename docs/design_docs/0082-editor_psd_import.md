# Design: Editor-Only Adobe Photoshop (.psd) Import

**Status:** Implemented
**Author:** jwmcglynn
**Model:** Withheld
**Created:** 2026-12-30

## Summary

This design added an importer for Adobe Photoshop files (`.psd`) to the editor. It converts layers,
shapes, gradients, masks, basic text and compatible layer effects into an editable SVG document, and
pixel layers into embedded PNG images. All code is in `//donner/editor/psd_import`, so that the engine
and Donner Tiny do not depend on it. The import parses the format itself instead of adding an external
library, and keeps the layers instead of importing only the flat picture, because people open these
files to edit them.

The shipped behavior, its limits and its tests are documented in
[Photoshop Import](../photoshop_import.md).

The original full design is recoverable from git history.
