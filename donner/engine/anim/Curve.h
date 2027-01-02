#pragma once
/// @file

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <ostream>
#include <span>
#include <vector>

#include "donner/base/Vector2.h"

namespace donner::engine {

/// Interpolation mode for the outgoing segment starting at a \ref CurveKey.
enum class CurveInterpolation : std::uint8_t {
  Constant,  ///< Step hold: keeps the starting key's value until the next key.
  Linear,    ///< Straight line between adjacent keys.
  Hermite,   ///< Cubic Hermite segment using per-second in/out slopes (Unity convention).
  Bezier,    ///< Normalized cubic Bezier easing using `outBezier` and `inBezier` handles.
};

/// Stream formatter for \ref CurveInterpolation.
inline std::ostream& operator<<(std::ostream& os, CurveInterpolation mode) {
  switch (mode) {
    case CurveInterpolation::Constant: return os << "Constant";
    case CurveInterpolation::Linear: return os << "Linear";
    case CurveInterpolation::Hermite: return os << "Hermite";
    case CurveInterpolation::Bezier: return os << "Bezier";
  }
  return os << "Unknown";
}

/// One keyframe on a scalar \ref Curve.
struct CurveKey {
  double time = 0.0;                                              ///< Time in seconds.
  double value = 0.0;                                             ///< Scalar value at `time`.
  CurveInterpolation interpolation = CurveInterpolation::Linear;  ///< Outgoing segment mode.
  double inSlope = 0.0;   ///< Incoming derivative (value units per second) for Hermite curves.
  double outSlope = 0.0;  ///< Outgoing derivative (value units per second) for Hermite curves.
  /// Outgoing normalized cubic Bezier control point `(x1, y1)`, with `x1` clamped to `[0, 1]`.
  Vector2d outBezier{1.0 / 3.0, 1.0 / 3.0};
  /// Incoming normalized cubic Bezier control point `(x2, y2)`, with `x2` clamped to `[0, 1]`.
  Vector2d inBezier{2.0 / 3.0, 2.0 / 3.0};

  /// Equality operator.
  bool operator==(const CurveKey& other) const = default;
};

/**
 * Scalar keyframe curve supporting constant (step), linear, Unity-style cubic Hermite, and cubic
 * Bezier easing segments.
 *
 * Keys are stored sorted by ascending time. Evaluating before the first key holds the first value;
 * evaluating at or after the last key holds the last value. An empty curve evaluates to 0.
 */
class Curve {
public:
  /// Infinite slope sentinel matching Unity's step-tangent convention on Hermite curves.
  static constexpr double kStepSlope = std::numeric_limits<double>::infinity();

  /// Constructs an empty curve.
  Curve() = default;

  /// Constructs a curve from \p keys, sorting them stably by ascending time.
  Curve(std::initializer_list<CurveKey> keys);

  /// Constructs a curve from \p keys, sorting them stably by ascending time.
  explicit Curve(std::vector<CurveKey> keys);

  /// Adds \p key while preserving ascending time order.
  void addKey(const CurveKey& key);

  /// Replaces all keys with \p keys, sorting stably by ascending time.
  void setKeys(std::vector<CurveKey> keys);

  /// Returns the sorted keys of this curve.
  [[nodiscard]] std::span<const CurveKey> keys() const { return keys_; }

  /// Returns true if the curve has no keys.
  [[nodiscard]] bool empty() const { return keys_.empty(); }

  /// Returns the time of the last key, or 0 for an empty curve.
  [[nodiscard]] double duration() const { return keys_.empty() ? 0.0 : keys_.back().time; }

  /// Evaluates the curve at \p time seconds.
  [[nodiscard]] double evaluate(double time) const;

  /// Function-call alias for \ref evaluate.
  [[nodiscard]] double operator()(double time) const { return evaluate(time); }

  /// Solves a normalized 1D cubic Bezier easing curve `(0,0) -> p1 -> p2 -> (1,1)` at progress
  /// `x` in `[0, 1]`.
  [[nodiscard]] static double EvaluateCubicBezierEasing(double x, const Vector2d& p1,
                                                        const Vector2d& p2);

private:
  void sortKeys();

  std::vector<CurveKey> keys_;
};

}  // namespace donner::engine
