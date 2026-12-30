#pragma once
/// @file

#include <cstddef>
#include <vector>

#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/lottie/LottieTypes.h"

namespace donner::lottie {

/**
 * Evaluate a cubic Bézier easing curve matching Lottie keyframe `o`/`i` handles.
 *
 * @param t Normalized time in `[0, 1]`.
 * @param easeOut Outgoing tangent handle `(x1, y1)`.
 * @param easeIn Incoming tangent handle `(x2, y2)`.
 * @return Eased progress value.
 */
[[nodiscard]] double SolveCubicBezierEase(double t, const Vector2d& easeOut,
                                          const Vector2d& easeIn);

/// Evaluate a scalar property at composition frame \p frame.
[[nodiscard]] double EvaluateScalar(const Property<double>& prop, double frame);

/// Evaluate a 2D vector property at composition frame \p frame, honoring spatial tangents.
[[nodiscard]] Vector2d EvaluateVector2(const Property<Vector2d>& prop, double frame);

/// Evaluate a color property at composition frame \p frame.
[[nodiscard]] Color4d EvaluateColor(const Property<Color4d>& prop, double frame);

/// Evaluate a Bézier shape property at composition frame \p frame.
[[nodiscard]] BezierShape EvaluateBezier(const Property<BezierShape>& prop, double frame);

/// Evaluate a packed numeric array property (e.g. gradient stops) at composition frame \p frame.
[[nodiscard]] std::vector<double> EvaluateDoubles(const Property<std::vector<double>>& prop,
                                                  double frame);

/// Evaluate a \ref TransformProps into a finite `parentFromLocal` transform at \p frame.
[[nodiscard]] Transform2d EvaluateTransform(const TransformProps& props, double frame);

/// Evaluate a repeater copy transform at \p frame for \p offset plus whole \p copyIndex steps,
/// keeping the offset's fractional scale decomposition, rotating before scaling around `anchor`,
/// and restoring `anchor` before applying `position`.
[[nodiscard]] Transform2d EvaluateRepeaterCopyTransform(const TransformProps& props, double frame,
                                                        double offset, double copyIndex);

/// Evaluate a repeater copy transform at \p frame and fractional copy factor \p copyFactor.
[[nodiscard]] Transform2d EvaluateRepeaterCopyTransform(const TransformProps& props, double frame,
                                                        double copyFactor);

/// Evaluate a \ref TransformProps opacity in `[0, 1]` at \p frame.
[[nodiscard]] double EvaluateOpacity(const TransformProps& props, double frame);

}  // namespace donner::lottie
