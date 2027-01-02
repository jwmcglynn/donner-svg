#pragma once
/// @file

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/engine/anim/AnimLimits.h"
#include "donner/engine/anim/Clip.h"
#include "donner/engine/anim/Skeleton2D.h"
#include "donner/svg/SVGDocument.h"

namespace donner::engine {

/// Complete rig loaded from an SVG file carrying `urn:donner:anim:1` metadata and bindings.
struct LoadedRig {
  svg::SVGDocument document;                       ///< Parsed SVG document in rest pose.
  Skeleton2D skeleton;                             ///< Bound 2D skeleton and constraints.
  std::map<std::string, Clip, std::less<>> clips;  ///< Optional clips embedded in the SVG.
  std::vector<AnimDiagnostic> warnings;            ///< Non-fatal diagnostics.

  /// Finds an embedded clip by name, or nullptr.
  [[nodiscard]] const Clip* findClip(std::string_view name) const;
};

/**
 * Loads an SVG character rig using the versioned `urn:donner:anim:1` XML namespace.
 *
 * The SVG renders the character in its rest pose in any standard viewer. Rig definitions live
 * inside `<metadata><anim:rig version="1">...</anim:rig></metadata>` (matched by namespace URI,
 * independent of prefix), and element bindings live as namespaced attributes (`anim:bone`,
 * `anim:skin`, `anim:weights`, `anim:slot`, `anim:fill-var`, `anim:stroke-var`).
 *
 * Enforces \p limits before allocating and fails closed with an \ref AnimError on unknown version,
 * cycles, duplicate IDs, missing references, or non-finite values.
 */
[[nodiscard]] Expected<LoadedRig, AnimError> LoadRigFromSvg(std::string_view svgSource,
                                                            const AnimLimits& limits = {});

/// Parses a single animation \ref Clip from a JSON object under \p limits.
[[nodiscard]] Expected<Clip, AnimError> ParseClipFromJson(std::string_view jsonSource,
                                                          const AnimLimits& limits = {});

/// Parses a JSON clip library (`{"version": 1, "clips": [...]}`) or single clip object into a map
/// keyed by clip name under \p limits.
[[nodiscard]] Expected<std::map<std::string, Clip, std::less<>>, AnimError>
ParseClipLibraryFromJson(std::string_view jsonSource, const AnimLimits& limits = {});

/// Serializes \p clip to a JSON string accepted by \ref ParseClipFromJson.
[[nodiscard]] std::string SerializeClipToJson(const Clip& clip);

}  // namespace donner::engine
