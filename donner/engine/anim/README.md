# donner/engine/anim

Clips, state-machine playback, and 2D skeletal animation for SVG characters in `namespace donner::engine`.

## Features

- **Clips & Curves** (`Curve.h`, `Clip.h`): transform, opacity, visibility, sprite/slot, color, arbitrary numeric, and draw-order tracks with constant, linear, Unity-style cubic Hermite (with `kStepSlope`), and cubic Bezier easing curves plus timed events.
- **Animator** (`Animator.h`): multi-layer state machine with conditioned transitions, cross-fade blending, one-shot triggers, layer masks, override/additive layers, 1D blend trees, and deterministic event dispatch even across large time steps.
- **Skeleton2D** (`Skeleton2D.h`): hierarchical bones with rest poses, rigid SVG element bindings, smooth-curve SVG `<path>` skinning (up to 4 bone weights per point with automatic distance-based initialization), runtime-swappable slots, color variables, per-pose draw order, analytic two-bone IK, look-at aiming, and damped spring physics for loose parts.
- **Rig & Clip Format** (`RigFormat.h`, `AnimLimits.h`): SVG files with the versioned `urn:donner:anim:1` XML namespace (`<metadata><anim:rig version="1">` + `anim:bone` / `anim:skin` / `anim:fill-var` attributes) render in rest pose in any standard SVG viewer. Clips load from JSON or inline XML under strict untrusted-input limits.
- **Preview Tool** (`//donner/engine/anim:rig_preview`): renders any clip to a side-by-side PNG contact sheet using Donner, with a built-in geometric test character (`idle`, `walk`, `jump`, `throw`, `hit`, `fall`).

## Example

```cpp
#include "donner/engine/anim/Animator.h"
#include "donner/engine/anim/RigFormat.h"
#include "donner/engine/anim/TestCharacter.h"

auto loaded = donner::engine::LoadRigFromSvg(donner::engine::TestCharacterRigSvg());
if (!loaded.has_value()) {
  return;
}
auto& rig = *loaded;
rig.skeleton.setSlot("hat", "hat_crown");
rig.skeleton.setColorVariable("primary", "#10b981");

donner::engine::Animator animator;
animator.addLayer({
    .name = "base",
    .defaultState = "walk",
    .states = {{.name = "walk", .clip = rig.findClip("walk")}},
});

std::vector<donner::engine::FiredEvent> events;
animator.advance(0.25, events);
rig.skeleton.applyClipSample(animator.sample());
rig.skeleton.evaluateWorldPoses();
rig.skeleton.stepSprings(0.25);
rig.skeleton.applyToDocument(rig.document);
```

## Preview Tool

```sh
bazel run //donner/engine/anim:rig_preview -- \
  --builtin --clip walk --frames 6 --width 128 --height 128 \
  --slot hat=hat_crown --color primary=#10b981 --out walk_strip.png
```
