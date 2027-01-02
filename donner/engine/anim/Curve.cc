#include "donner/engine/anim/Curve.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace donner::engine {
namespace {

constexpr int kNewtonIterations = 8;
constexpr int kBisectionIterations = 24;
constexpr double kBezierEpsilon = 1e-7;

double SampleCubicBezier1D(double u, double c1, double c2) {
  const double oneMinusU = 1.0 - u;
  return 3.0 * oneMinusU * oneMinusU * u * c1 + 3.0 * oneMinusU * u * u * c2 + u * u * u;
}

double SampleCubicBezierDerivative1D(double u, double c1, double c2) {
  const double oneMinusU = 1.0 - u;
  return 3.0 * oneMinusU * oneMinusU * c1 + 6.0 * oneMinusU * u * (c2 - c1) +
         3.0 * u * u * (1.0 - c2);
}

double SolveCubicBezierParameter(double x, double x1, double x2) {
  double u = x;
  for (int i = 0; i < kNewtonIterations; ++i) {
    const double err = SampleCubicBezier1D(u, x1, x2) - x;
    if (std::abs(err) <= kBezierEpsilon) {
      return u;
    }
    const double deriv = SampleCubicBezierDerivative1D(u, x1, x2);
    if (std::abs(deriv) < 1e-9) {
      break;
    }
    const double nextU = u - err / deriv;
    if (nextU < 0.0 || nextU > 1.0) {
      break;
    }
    u = nextU;
  }

  double lo = 0.0;
  double hi = 1.0;
  u = x;
  for (int i = 0; i < kBisectionIterations; ++i) {
    const double val = SampleCubicBezier1D(u, x1, x2);
    if (std::abs(val - x) <= kBezierEpsilon) {
      break;
    }
    if (val < x) {
      lo = u;
    } else {
      hi = u;
    }
    u = 0.5 * (lo + hi);
  }
  return u;
}

double SafeFinite(double value, double fallback) {
  return std::isfinite(value) ? value : fallback;
}

double EvaluateSegment(const CurveKey& a, const CurveKey& b, double time) {
  const double dt = b.time - a.time;
  if (!(dt > 0.0) || !std::isfinite(dt)) {
    return b.value;
  }

  const double p = std::clamp((time - a.time) / dt, 0.0, 1.0);
  switch (a.interpolation) {
    case CurveInterpolation::Constant: return a.value;
    case CurveInterpolation::Linear: return a.value + (b.value - a.value) * p;
    case CurveInterpolation::Hermite: {
      if (std::isinf(a.outSlope) || std::isinf(b.inSlope)) {
        return a.value;
      }
      const double p2 = p * p;
      const double p3 = p2 * p;
      return (2.0 * p3 - 3.0 * p2 + 1.0) * a.value + (p3 - 2.0 * p2 + p) * a.outSlope * dt +
             (-2.0 * p3 + 3.0 * p2) * b.value + (p3 - p2) * b.inSlope * dt;
    }
    case CurveInterpolation::Bezier: {
      const double eased = Curve::EvaluateCubicBezierEasing(p, a.outBezier, b.inBezier);
      return a.value + (b.value - a.value) * eased;
    }
  }
  return a.value;
}

}  // namespace

Curve::Curve(std::initializer_list<CurveKey> keys) : keys_(keys) {
  sortKeys();
}

Curve::Curve(std::vector<CurveKey> keys) : keys_(std::move(keys)) {
  sortKeys();
}

void Curve::addKey(const CurveKey& key) {
  keys_.push_back(key);
  sortKeys();
}

void Curve::setKeys(std::vector<CurveKey> keys) {
  keys_ = std::move(keys);
  sortKeys();
}

void Curve::sortKeys() {
  std::stable_sort(keys_.begin(), keys_.end(),
                   [](const CurveKey& lhs, const CurveKey& rhs) { return lhs.time < rhs.time; });
}

double Curve::EvaluateCubicBezierEasing(double x, const Vector2d& p1, const Vector2d& p2) {
  if (!std::isfinite(x) || x <= 0.0) {
    return 0.0;
  }
  if (x >= 1.0) {
    return 1.0;
  }

  // INVARIANT: Clamping x control points to [0, 1] keeps x(u) monotonic so Newton/bisection
  // converges to the unique root without diverging on untrusted curve handles.
  const double x1 = std::clamp(SafeFinite(p1.x, 1.0 / 3.0), 0.0, 1.0);
  const double y1 = SafeFinite(p1.y, 1.0 / 3.0);
  const double x2 = std::clamp(SafeFinite(p2.x, 2.0 / 3.0), 0.0, 1.0);
  const double y2 = SafeFinite(p2.y, 2.0 / 3.0);

  const double u = SolveCubicBezierParameter(x, x1, x2);
  return SampleCubicBezier1D(u, y1, y2);
}

double Curve::evaluate(double time) const {
  if (keys_.empty() || !std::isfinite(time)) {
    return 0.0;
  }
  if (time <= keys_.front().time) {
    return keys_.front().value;
  }
  if (time >= keys_.back().time) {
    return keys_.back().value;
  }

  auto upper = std::upper_bound(keys_.begin(), keys_.end(), time,
                                [](double t, const CurveKey& key) { return t < key.time; });
  if (upper == keys_.begin()) {
    return keys_.front().value;
  }
  if (upper == keys_.end()) {
    return keys_.back().value;
  }
  const CurveKey& b = *upper;
  const CurveKey& a = *(upper - 1);
  return EvaluateSegment(a, b, time);
}

}  // namespace donner::engine
