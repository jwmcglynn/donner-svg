# donner/engine/core

Deterministic simulation primitives, scene serialization, prefabs, and play-mode sessions.

## Key Types

- `GameLoop`: fixed 60 Hz simulation clock with variable draw interpolation, max steps per frame,
  pause, single step, and time scale.
- `Rng`: platform-independent xoshiro256** generator seeded with SplitMix64, with `fork()` and
  state snapshot/restore.
- `World`: EnTT registry wrapper with non-reused `StableId`s, parent/child tree, 2D (`Transform2D`)
  and 3D (`Transform3D`) hierarchical transforms, and deterministic `stateHash()`.
- `InputMap` / `InputState` / `InputRecording`: named actions bound to keyboard, pointer, touch,
  and gamepad inputs, with versioned binary recording and replay.
- `System` / `SystemScheduler`: deterministic ordered execution of simulation systems.
- `Scene`: load/save for 2D SVG scenes (namespace `https://donner.dev/ns/engine/1`) and 3D JSON
  scenes, canonical byte-for-byte saving, resource limits, line/column diagnostics, and
  `ResolvePrefabs()` with per-instance overrides.
- `PlaySession`: isolated play-mode clone of an authored `Scene` with pause, single-step, stop,
  and `keepChange()` to promote chosen runtime values back to the authored scene.

## Example

```cpp
#include "donner/engine/core/InputMap.h"
#include "donner/engine/core/PlaySession.h"
#include "donner/engine/core/Scene.h"

using namespace donner::engine;

Scene scene = LoadScene(svgOrJsonText).result();
InputMap input;
input.bind("jump", InputSource::FromKey(Key::Space));

PlaySession session(scene, PlaySessionOptions{.actionNames = input.actionNames()});
session.start(/*seed=*/1337);
input.handleEvent(InputEvent::KeyDown(Key::Space));
session.advance(1.0 / 60.0, input);
session.pause();
session.keepTransform2D(StableId{1});
session.stop();
```

## Build and Test

```sh
bazel test //donner/engine/core:all
```
