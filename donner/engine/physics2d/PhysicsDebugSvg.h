#pragma once
/// @file

#include <optional>
#include <span>

#include "donner/base/Box.h"
#include "donner/engine/physics2d/PhysicsTypes.h"
#include "donner/engine/physics2d/PhysicsWorld2D.h"
#include "donner/svg/SVGDocument.h"

namespace donner::engine {

/// Options controlling debug SVG document generation for \ref PhysicsWorld2D.
struct DebugSvgOptions {
  /// Output SVG canvas width in pixels.
  double widthPx = 800.0;
  /// Output SVG canvas height in pixels.
  double heightPx = 600.0;
  /// Flip Y coordinates (`svgY = -worldY`) so Y-up physics worlds display upright in SVG.
  bool flipY = true;
  /// Margin added around auto-fitted bounds in world units.
  double padding = 1.0;
  /// Stroke width in world units (when <= 0, auto-scaled from viewBox extent).
  double strokeWidth = 0.0;
  /// Optional explicit SVG-space viewBox; if unset, auto-fitted to world shapes.
  std::optional<Box2d> viewBox;
  /// Draw linear velocity vectors on moving bodies.
  bool drawVelocities = false;
  /// Multiplier converting velocity (m/s) into arrow length (meters).
  double velocityScale = 0.25;
  /// Draw a radius orientation line inside circles.
  bool drawCircleOrientation = true;
};

/**
 * Build a \ref donner::svg::SVGDocument visualizing every live shape in \p world.
 *
 * Emits `<circle>`, `<polygon>`, `<polyline>`, `<path>` (for capsules), and `<line>` elements
 * styled by body type (static, kinematic, awake/sleeping dynamic, sensor, and chain) with an
 * automatically fitted or caller-specified `viewBox`.
 *
 * @param world Physics world to inspect.
 * @param options Visualization options.
 * @param extraCapsules Optional additional world-space capsules (e.g., standalone character
 *   controllers without an attached body) drawn in the overlay group.
 * @return Populated SVG document ready for Donner rendering or serialization.
 */
[[nodiscard]] svg::SVGDocument BuildDebugSvgDocument(
    const PhysicsWorld2D& world, const DebugSvgOptions& options = {},
    std::span<const CapsuleShape> extraCapsules = {});

}  // namespace donner::engine
