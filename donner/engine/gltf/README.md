# donner/engine/gltf

Bounded glTF 2.0 and GLB importer, GLB writer, and procedural mesh builder in
`donner::engine`.

## Capabilities

- **Importer (`GltfImporter`)**: loads `.gltf` JSON and `.glb` binary containers
  with strict pre-allocation limits (`GltfLimits`), overflow-checked buffer
  views, accessors, and sparse accessors, normal generation when `NORMAL` is
  missing, materials, node hierarchies with world matrices, skins, animations,
  bounding boxes, and embedded PNG/JPEG decoding via Donner's decoders.
- **Untrusted input safety**: external schemes (`http:`, `https:`, `file:`,
  etc.) and path traversals are always refused. Relative sibling files beside a
  `.gltf` are disabled by default and only opened within the base directory
  without following symlinks when `GltfLoadOptions::allowExternalFiles` is set.
- **Procedural meshes (`MeshBuilder`)**: `Cube`, `Ramp`, `RoundedBox`,
  `Cylinder`, `Cone`, `LowPolyRock`, and `LowPolyTree`, plus normal/bounds
  helpers.
- **GLB writer (`GltfWriter`)**: serializes `GltfAsset`, `GltfMesh`, or
  `GltfPrimitive` (including RGBA8 textures encoded as PNG) to `.glb` bytes or
  files.

## Example

```cpp
#include "donner/engine/gltf/GltfImporter.h"
#include "donner/engine/gltf/GltfWriter.h"
#include "donner/engine/gltf/MeshBuilder.h"

using namespace donner::engine;

GltfPrimitive tile = MeshBuilder::RoundedBox({2.0f, 1.0f, 2.0f}, 0.15f);
GlbWriteResult glb = GltfWriter::WritePrimitiveGlb(tile, "ground_tile");
if (const auto* bytes = std::get_if<std::vector<std::uint8_t>>(&glb)) {
  GltfLoadOptions options;
  options.limits.maxTotalVertices = 65536;
  GltfLoadResult loaded = GltfImporter::LoadFromBytes(*bytes, options);
  if (const auto* asset = std::get_if<GltfAsset>(&loaded)) {
    const Box3f worldBounds = asset->bounds;
    (void)worldBounds;
  }
}
```

## Targets

- `//donner/engine/gltf:gltf` (umbrella library: types, importer, writer, builder)
- `//donner/engine/gltf:mesh_builder_tests`
- `//donner/engine/gltf:gltf_writer_tests`
- `//donner/engine/gltf:gltf_importer_tests`
- `//donner/engine/gltf:gltf_limits_tests`
- `//donner/engine/gltf:gltf_importer_fuzzer`
