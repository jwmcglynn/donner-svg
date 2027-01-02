# donner/engine/physics2d

Deterministic 2D rigid-body physics, platformer character control, and SVG debug
visualization over Box2D v3.1.1 without exposing Box2D types in public headers.

## Targets

- `//donner/engine/physics2d:physics2d_core`: `PhysicsWorld2D`,
  `CharacterController2D`, `PhysicsTypes`, and snapshot serialization.
- `//donner/engine/physics2d:physics2d`: Adds `BuildDebugSvgDocument` returning
  a `donner::svg::SVGDocument`.

## Features

- **Bodies & Shapes**: Static, kinematic, and dynamic bodies with circles,
  oriented boxes, capsules, convex polygons, polylines, and flattened SVG
  `donner::Path` chains.
- **Materials & Forces**: Mass/weight overrides, density, friction, restitution,
  bullets (CCD), forces, and impulses at arbitrary world points.
- **Queries & Events**: Collision filters, sensors, contact begin/end/hit events
  with solver impulses, ray casts, shape casts, and overlap queries.
- **Determinism**: Fixed-step accumulator, ascending handle ordering, 64-bit
  FNV-1a `stateHash()`, and validated binary snapshot/restore.
- **Platformer Controller**: `CharacterController2D` with capsule sweeps,
  walkable slopes, step climbing, coyote time, jump buffering, variable jump
  height, one-way platforms, moving platforms, and timed knockback override.
- **Debug Output**: `BuildDebugSvgDocument` exports live shapes to an SVG DOM.

## Example

```cpp
#include "donner/engine/physics2d/CharacterController2D.h"
#include "donner/engine/physics2d/PhysicsDebugSvg.h"
#include "donner/engine/physics2d/PhysicsWorld2D.h"

using namespace donner::engine;

PhysicsWorldConfig config;
config.gravity = {0.0, -9.81};
PhysicsWorld2D world(config);

BodyDesc groundDesc;
groundDesc.type = BodyType::Static;
BodyId ground = world.createBody(groundDesc).value();
(void)world.addBox(ground, BoxShape{.halfWidth = 20.0, .halfHeight = 0.5});

BodyDesc ballDesc;
ballDesc.position = {0.0, 5.0};
ballDesc.massOverride = 2.0;
BodyId ball = world.createBody(ballDesc).value();
ShapeDesc ballShape;
ballShape.material.restitution = 0.6;
(void)world.addCircle(ball, CircleShape{.radius = 0.5}, ballShape);

for (int i = 0; i < 60; ++i) {
  world.step();
}

const uint64_t hash = world.stateHash();
const PhysicsSnapshot saved = world.snapshot();
donner::svg::SVGDocument debugDoc = BuildDebugSvgDocument(world);
```

## Coordinate System

All physics math uses Y-up coordinates (`+Y` up, gravity along `-Y`).
`BuildDebugSvgDocument` flips Y by default (`flipY = true`) so worlds render
upright in SVG space.
