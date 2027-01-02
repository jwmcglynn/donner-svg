# Donner Engine (work in progress)

Experimental game engine libraries on top of Donner's SVG renderer. This branch is a development
branch: its parts are meant to be split into separate pull requests against `main` after review.
The interfaces may change at any time.

| Folder      | Contents                                                                     |
| ----------- | ---------------------------------------------------------------------------- |
| `core`      | Game loop, random numbers, world, input, scenes, play sessions and replay    |
| `assets`    | Asset database of a project with stable IDs and change notifications         |
| `anim`      | Curves, clips, animator, 2D skeleton with IK and skinning, and a rig format  |
| `particles` | Particle effects with a JSON and an SVG attribute form, and a preview tool   |
| `physics2d` | 2D physics on Box2D, character controller, and debug shapes as SVG           |
| `audio`     | Decoder, mixer and outputs, and an offline tool that renders sound to a file |
| `gltf`      | glTF 2.0 importer with limits, and a GLB writer                              |
| `render3d`  | Toon shaded 3D renderer with outlines, shadows, and SVG cards and decals     |
| `net`       | WebSocket client and two-player turn-based session                           |
| `editor`    | Tool for scenes, tiles and SVG assets, with an embedded SVG editor and play  |

Run all tests with `bazel test //donner/engine/...`.

## Example

```cpp
#include "donner/engine/assets/AssetDatabase.h"
#include "donner/engine/core/PlaySession.h"
#include "donner/engine/core/Scene.h"

using namespace donner::engine;

auto maybeDb = AssetDatabase::Open("project");
auto& db = maybeDb.result();
db.refresh();

auto raw = db.readBytesByPath("levels/stage1.scene.svg");
Scene scene = LoadScene(raw.result()).result();

PlaySession session(scene);
session.start(/*seed=*/42);
session.advance(1.0 / 60.0, ActionFrame{});
session.stop();
```

## Design Principles

- Deterministic simulation: fixed 60 Hz steps, `-ffp-contract=off`, seeded `Rng`, and recorded
  `ActionFrame` inputs so replays reproduce exact state hashes.
- No C++ exceptions: all load, save, and I/O operations return `donner::ParseResult<T>`.
- Fail closed on untrusted inputs: explicit size, depth, and count limits checked before
  allocating memory, with line-and-column diagnostics.
