# Donner Engine

Modular C++20 game runtime built on Donner's SVG, JSON, XML, GPU, and ECS foundations.

## Modules

- `donner/engine/core` (`//donner/engine/core`): fixed-step `GameLoop`, deterministic `Rng`,
  EnTT-backed `World` with stable entity IDs and 2D/3D transforms, `InputMap` / `InputRecording`,
  ordered `SystemScheduler`, 2D SVG and 3D JSON `Scene` files with prefabs and overrides, and
  `PlaySession` play mode.
- `donner/engine/assets` (`//donner/engine/assets`): project-scoped `AssetDatabase` with stable
  IDs in `.meta.json` sidecar files, change notifications, and strict project-root containment.

Additional engine modules (`anim`, `audio`, `gltf`, `net`, `particles`, `physics2d`, `render3d`)
build alongside `core` and `assets` under `donner/engine/`.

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
