# donner/engine/render3d

GPU-backed 3D stage renderer built on `donner::gpu` (Vulkan, Metal, browser WebGPU) that makes
3D geometry look like flat vector illustrations alongside Donner-rendered SVG cards and decals.

## Features

- Meshes (`position`, `normal`, `color`, `uv`) and per-instance transforms, tints, textures, and
  outline groups (`Mesh`, `MeshInstance`, `MeshPrimitives`).
- Perspective and orthographic cameras with hardware `Depth32Float` depth testing.
- One directional toon light with 2 or 3 hard steps, tinted shadow color instead of black,
  stepped rim light, and a hard-edged flat shadow map.
- Even-width screen-space silhouette and crease outlines, banded distance fog, banded sky
  gradient, and supersampled antialiasing (`samplesPerAxis`).
- SVG in the world (`SvgTextureCache`, `SvgCard`, `SvgDecal`): rasterized by Donner at the
  projected pixel resolution, redrawn only when the SVG content, revision, or size changes.
- Windowless CLI preview tool: `render3d_preview scene.json out.png`.

## Example

```cpp
#include "donner/engine/render3d/HeadlessDevice.h"
#include "donner/engine/render3d/MeshPrimitives.h"
#include "donner/engine/render3d/Renderer3D.h"
#include "donner/engine/render3d/SceneJson.h"

using namespace donner::engine::render3d;

auto device = CreateHeadlessDevice();
Renderer3D renderer(*device.value());

Scene3D scene;
auto tile = Mesh::Create(MakeBox({4, 0.5f, 4}, {0.96f, 0.98f, 1, 1}, {0.75f, 0.84f, 0.96f, 1}));
scene.instances.push_back(MeshInstance{.mesh = tile.value(), .outlineGroup = 1});
scene.cards.push_back(SvgCard{
    .svg = SvgSource{"badge", "<svg viewBox='0 0 64 64'><circle cx='32' cy='32' r='26' fill='#e8534a'/></svg>"},
    .basePosition = {0, 0.5f, 0},
});

auto image = renderer.render(scene, FrameSettings{.width = 640, .height = 360, .samplesPerAxis = 2});
if (image.has_value()) {
  (void)WriteRgbaPngFile("stage.png", image.value());
}
```

## Preview CLI & Tests

```sh
# Render the demo snowy stage headlessly (software Vulkan on Linux if no GPU is present):
bazel run //donner/engine/render3d:render3d_preview -- \
    donner/engine/render3d/demo/demo_scene.json preview.png

# Run unit, limit, SVG cache, and pixelmatch image-comparison tests:
bazel test //donner/engine/render3d:render3d_tests
```
