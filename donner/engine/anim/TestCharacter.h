#pragma once
/// @file

#include <string_view>

namespace donner::engine {

/// Returns an original geometric SVG character rig using the `urn:donner:anim:1` namespace.
///
/// The SVG renders the character in its rest pose in any standard SVG viewer and includes:
/// - 12-bone skeleton (root, torso, head, spring-driven scarf tail, two-bone arms and legs)
/// - Rigidly bound SVG parts and a smoothly skinned cubic `<path>` scarf
/// - Swappable `hat` and `shirt` slots and named color variables (`primary`, `accent`, `skin`)
/// - Two-bone IK (`throw_ik`), head look-at (`head_look`), and spring (`scarf_spring`)
/// - Six clips: `idle`, `walk`, `jump`, `throw`, `hit`, and `fall`
[[nodiscard]] std::string_view TestCharacterRigSvg();

}  // namespace donner::engine
