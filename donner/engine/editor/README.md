# `donner/engine/editor`

Integrated Unity-style level, tile, and SVG editor for the Donner Engine, built on Dear ImGui and Donner's existing SVG editor classes.

## Features

- **Command-driven `EditorModel`**: project folder confinement, `.meta.json` asset IDs, canonical JSON scenes, selection, dirty state, and full undo/redo for entity CRUD, reparenting, transforms, component values, asset instantiation, tile paint/erase, and prefab override apply/revert.
- **ImGui Panels**: `ToolbarPanel` (play/pause/step/stop), `HierarchyPanel` (tree + drag reparent), `InspectorPanel` (auto-generated from `ComponentRegistry` with names, ranges, and units), `AssetsPanel` (folders, thumbnails, search, drag-to-scene, import), and `ConsolePanel`.
- **3D Scene View (`ISceneViewport`)**: orbit/pan/zoom camera, play-plane grid, entity picking, snapped move/rotate/scale gizmos, asset drop instantiation, `RecordingSceneViewport` for tests, and `SoftwareSceneViewport` for headless previews.
- **Tile Painting**: `.tileset.json` palettes, brush/rectangle/erase tools, 90-degree rotation, Y height levels, and merged 2D play-plane collision outline extraction.
- **Embedded Donner SVG Editor**: double-clicking any SVG asset or instance opens Donner's `EditorApp`, `LayersPanel`, and `TextEditor` in a central tab with immediate live scene preview updates and direct asset saving.
- **Play Mode (`GameModule`)**: clones the open scene into a live `World` in milliseconds, tints the editor frame while running/paused, restores the authored scene byte-for-byte on stop, and supports "Keep" to promote chosen runtime values back as undoable commands.

## Example

```cpp
#include "donner/engine/editor/EngineEditorApp.h"

int main() {
  donner::engine::EngineEditorApp app;
  auto status = app.runHeadlessDemoScript("demo_project", "demo_shots");
  return status.has_value() ? 0 : 1;
}
```

## Targets

- `//donner/engine/editor:engine_editor` — runnable example application (`--headless-script <out_dir>`).
- `//donner/engine/editor:editor_model_tests`
- `//donner/engine/editor:editor_panels_tests`
- `//donner/engine/editor:scene_viewport_tests`
- `//donner/engine/editor:tile_painter_tests`
- `//donner/engine/editor:embedded_svg_editor_tests`
- `//donner/engine/editor:play_mode_tests`
- `//donner/engine/editor:engine_editor_app_tests`
