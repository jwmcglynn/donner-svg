# donner/engine/particles

Deterministic, fixed-step 2D particle simulation and SVG rendering module for Donner.

## Features

- **Descriptions**: Load untrusted effects from JSON (`ParseParticleEffectJson`) or namespaced SVG
  attributes (`ParseEffectFromSvgDocument`, namespace `https://donnersvg.com/ns/particles`) with
  strict upfront resource limits (`ParticleLimits`) and error return values (`Expected`).
- **Simulation**: Seeded SplitMix64 PRNG, fixed timestep (`stepFixed`), duration, looping, prewarm,
  delay, rate over time/distance, timed bursts, emission shapes (`point`, `circle`, `circleEdge`,
  `cone`, `edge`, `box`), gravity, world/local space, curves and gradients over lifetime (velocity,
  limit-velocity damping, size, color, rotation), multi-octave 2D noise, texture-sheet flipbook
  frames, birth/death sub-emitters, ribbon trails, and hard particle caps.
- **Rendering**:
  - `DomParticleRenderer`: reusable pool of SVG `<use>` elements (and trail `<path>` elements) in
    an `SVGDocument`, supporting `plus-lighter` additive blending.
  - `DirectParticleRenderer`: fast path submitting cached vector `Path` instances or batched sprite
    sheets directly to `svg::RendererInterface`.
- **Preview tool**: `//donner/engine/particles:particle_preview` renders an effect as a horizontal
  strip of PNG frames.

## Example

```cpp
#include "donner/engine/particles/ParticleJson.h"
#include "donner/engine/particles/ParticleRenderer.h"
#include "donner/engine/particles/ParticleSimulator.h"
#include "donner/svg/renderer/Renderer.h"

using namespace donner::engine;

auto effect = ParseParticleEffectJson(R"({
  "duration": 1.0,
  "loop": false,
  "seed": 7,
  "maxParticles": 100,
  "rate": 0,
  "bursts": [{"time": 0.0, "count": 24}],
  "shape": {"type": "circle", "radius": 8},
  "startLifetime": [0.4, 0.7],
  "startSpeed": [40, 90],
  "sizeOverLifetime": [[0, 1], [1, 0]],
  "colorOverLifetime": [{"time": 0, "color": "#ffdd55ff"}, {"time": 1, "color": "#ff440000"}],
  "blendMode": "additive",
  "visual": "star"
})");

auto system = ParticleSystem::Create(*effect);
system->setEmitterTransform(donner::Transform2d::Translate(64.0, 64.0));
system->play();
system->stepFixed(0.25);

donner::svg::Renderer renderer;
DirectParticleRenderer fastRenderer;
fastRenderer.draw(renderer, *system, {.size = {128.0, 128.0}, .devicePixelRatio = 1.0});
```

## CLI Preview

```sh
bazel run //donner/engine/particles:particle_preview -- \
  --output strip.png --frames 8 --width 128 --height 128 --duration 0.8
```
