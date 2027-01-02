# donner/engine/assets

Project-scoped asset database with stable IDs persisted in `.meta.json` sidecar files.

## Capabilities

- Tracks `svg`, `gltf`, `audio`, `rig`, `particles`, `scene`, and `prefab` assets under one
  project directory.
- Generates deterministic, collision-free 64-bit `AssetId`s stored in `<file>.meta.json` so moving
  an asset with its sidecar preserves references.
- Lookup by `AssetId` (`findById`), project-relative path (`findByPath`), or `AssetType`
  (`listByType`).
- Change notifications (`Added`, `Modified`, `Moved`, `Removed`) via `addChangeListener()`.
- Strict project containment: refuses absolute paths, `..` traversal, URL schemes, and symlinks
  resolving outside the project root; enforces file size, metadata size, depth, and asset limits
  before allocating.

## Example

```cpp
#include "donner/engine/assets/AssetDatabase.h"

using namespace donner::engine;

auto maybeDb = AssetDatabase::Open("my_project");
AssetDatabase& db = maybeDb.result();
db.addChangeListener([](const std::vector<AssetChange>& changes) {
  for (const AssetChange& change : changes) {
    // Handle Added, Modified, Moved, or Removed assets.
  }
});

db.refresh();
if (auto hero = db.findByPath("sprites/hero.svg")) {
  auto bytes = db.readBytes(hero->id);
}
```

## Build and Test

```sh
bazel test //donner/engine/assets:all
```
