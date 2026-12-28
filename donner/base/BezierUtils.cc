#include "donner/base/BezierUtils.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "donner/base/MathUtils.h"

namespace donner {

namespace {

/// Linear interpolation between two points using double precision.
Vector2d Lerp2d(const Vector2d& a, const Vector2d& b, double t) {
  return a * (1.0 - t) + b * t;
}

/// Maximum recursion depth for cubic-to-quadratic approximation.
constexpr int kMaxApproximationDepth = 10;

/// Recursive helper for ApproximateCubicWithQuadratics.
bool approximateCubicWithQuadraticsImpl(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                        const Vector2d& p3, double tolerance,
                                        std::size_t maximumOutputPoints, std::vector<Vector2d>& out,
                                        int depth) {
  const Vector2d q1 = (3.0 * (p1 + p2) - p0 - p3) * 0.25;

  // INVARIANT: This error must not be an underestimate, or the result exceeds the tolerance. c1 and
  // c2 are the control points of the cubic that equals the quadratic. Two cubics with the same
  // endpoints are at most 3/4 of the largest distance between their matching control points apart.

  const Vector2d c1 = p0 + (q1 - p0) * (2.0 / 3.0);
  const Vector2d c2 = p3 + (q1 - p3) * (2.0 / 3.0);
  const double err1 = (p1 - c1).length();
  const double err2 = (p2 - c2).length();
  const double error = std::max(err1, err2);

  if (error <= tolerance || depth >= kMaxApproximationDepth) {
    if (out.size() > maximumOutputPoints || maximumOutputPoints - out.size() < 2u) {
      return false;
    }
    out.push_back(q1);
    out.push_back(p3);
    return true;
  }

  auto [left, right] = SplitCubic(p0, p1, p2, p3, 0.5);
  if (!approximateCubicWithQuadraticsImpl(left[0], left[1], left[2], left[3], tolerance,
                                          maximumOutputPoints, out, depth + 1)) {
    return false;
  }
  return approximateCubicWithQuadraticsImpl(right[0], right[1], right[2], right[3], tolerance,
                                            maximumOutputPoints, out, depth + 1);
}

double Bezier(double t, double first, double second) {
  const double inverse = 1 - t;
  return 3 * inverse * inverse * t * first + 3 * inverse * t * t * second + t * t * t;
}

}  // namespace

double SampleTimingBezier(double progress, std::span<const double, 4> controls) {
  double low = 0;
  double high = 1;
  // INVARIANT: The derivative can be zero at either endpoint, where a Newton step would divide by
  // zero. Bisection does not need it.
  for (int iteration = 0; iteration < 48; ++iteration) {
    const double middle = (low + high) * 0.5;
    if (Bezier(middle, controls[0], controls[2]) < progress) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return Bezier((low + high) * 0.5, controls[1], controls[3]);
}

SmallVector<double, 1> QuadraticXExtrema(const Vector2d& p0, const Vector2d& p1,
                                         const Vector2d& p2) {
  SmallVector<double, 1> result;

  const double denom = p0.x - 2.0 * p1.x + p2.x;
  if (std::abs(denom) > 1e-12) {
    const double t = (p0.x - p1.x) / denom;
    if (t > 0.0 && t < 1.0) {
      result.push_back(t);
    }
  }

  return result;
}

SmallVector<double, 2> CubicXExtrema(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                     const Vector2d& p3) {
  SmallVector<double, 2> result;

  const double a0 = p1.x - p0.x;
  const double a1 = p2.x - p1.x;
  const double a2 = p3.x - p2.x;

  const double a = a0 - 2.0 * a1 + a2;
  const double b = 2.0 * (a1 - a0);
  const double c = a0;

  if (std::abs(a) < 1e-12) {
    // INVARIANT: SolveQuadratic divides by the first coefficient and finds no root when it is zero.
    // Without this case, a curve whose derivative is linear loses its extremum.
    if (std::abs(b) > 1e-12) {
      const double t = -c / b;
      if (t > 0.0 && t < 1.0) {
        result.push_back(t);
      }
    }
  } else {
    auto sol = SolveQuadratic(a, b, c);
    if (sol.hasSolution) {
      double t0 = sol.solution[0];
      double t1 = sol.solution[1];
      if (t0 > t1) {
        std::swap(t0, t1);
      }
      if (t0 > 0.0 && t0 < 1.0) {
        result.push_back(t0);
      }
      if (t1 > 0.0 && t1 < 1.0 && std::abs(t1 - t0) > 1e-12) {
        result.push_back(t1);
      }
    }
  }

  return result;
}

Vector2d EvalQuadratic(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2, double t) {
  const double s = 1.0 - t;
  return p0 * (s * s) + p1 * (2.0 * s * t) + p2 * (t * t);
}

Vector2d EvalCubic(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2, const Vector2d& p3,
                   double t) {
  const double s = 1.0 - t;
  const double s2 = s * s;
  const double t2 = t * t;
  return p0 * (s2 * s) + p1 * (3.0 * s2 * t) + p2 * (3.0 * s * t2) + p3 * (t2 * t);
}

std::pair<std::array<Vector2d, 3>, std::array<Vector2d, 3>> SplitQuadratic(const Vector2d& p0,
                                                                           const Vector2d& p1,
                                                                           const Vector2d& p2,
                                                                           double t) {
  const Vector2d q0 = Lerp2d(p0, p1, t);
  const Vector2d q1 = Lerp2d(p1, p2, t);
  const Vector2d m = Lerp2d(q0, q1, t);

  return {std::array<Vector2d, 3>{p0, q0, m}, std::array<Vector2d, 3>{m, q1, p2}};
}

std::pair<std::array<Vector2d, 4>, std::array<Vector2d, 4>> SplitCubic(
    const Vector2d& p0, const Vector2d& p1, const Vector2d& p2, const Vector2d& p3, double t) {
  const Vector2d q0 = Lerp2d(p0, p1, t);
  const Vector2d q1 = Lerp2d(p1, p2, t);
  const Vector2d q2 = Lerp2d(p2, p3, t);

  const Vector2d r0 = Lerp2d(q0, q1, t);
  const Vector2d r1 = Lerp2d(q1, q2, t);

  const Vector2d m = Lerp2d(r0, r1, t);

  return {std::array<Vector2d, 4>{p0, q0, r0, m}, std::array<Vector2d, 4>{m, r1, q2, p3}};
}

void ApproximateCubicWithQuadratics(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                    const Vector2d& p3, double tolerance,
                                    std::vector<Vector2d>& out) {
  (void)approximateCubicWithQuadraticsImpl(p0, p1, p2, p3, tolerance,
                                           std::numeric_limits<std::size_t>::max(), out, 0);
}

bool ApproximateCubicWithQuadratics(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                    const Vector2d& p3, double tolerance,
                                    std::size_t maximumOutputPoints, std::vector<Vector2d>& out) {
  if (out.size() > maximumOutputPoints) {
    return false;
  }
  return approximateCubicWithQuadraticsImpl(p0, p1, p2, p3, tolerance, maximumOutputPoints, out, 0);
}

SmallVector<double, 1> QuadraticYExtrema(const Vector2d& p0, const Vector2d& p1,
                                         const Vector2d& p2) {
  SmallVector<double, 1> result;

  const double denom = p0.y - 2.0 * p1.y + p2.y;
  if (std::abs(denom) > 1e-12) {
    const double t = (p0.y - p1.y) / denom;
    if (t > 0.0 && t < 1.0) {
      result.push_back(t);
    }
  }

  return result;
}

SmallVector<double, 2> CubicYExtrema(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                     const Vector2d& p3) {
  SmallVector<double, 2> result;

  const double a0 = p1.y - p0.y;
  const double a1 = p2.y - p1.y;
  const double a2 = p3.y - p2.y;

  const double a = a0 - 2.0 * a1 + a2;
  const double b = 2.0 * (a1 - a0);
  const double c = a0;

  if (std::abs(a) < 1e-12) {
    // INVARIANT: SolveQuadratic divides by the first coefficient and finds no root when it is zero.
    // Without this case, a curve whose derivative is linear loses its extremum.
    if (std::abs(b) > 1e-12) {
      const double t = -c / b;
      if (t > 0.0 && t < 1.0) {
        result.push_back(t);
      }
    }
  } else {
    auto sol = SolveQuadratic(a, b, c);
    if (sol.hasSolution) {
      double t0 = sol.solution[0];
      double t1 = sol.solution[1];
      if (t0 > t1) {
        std::swap(t0, t1);
      }
      if (t0 > 0.0 && t0 < 1.0) {
        result.push_back(t0);
      }
      if (t1 > 0.0 && t1 < 1.0 && std::abs(t1 - t0) > 1e-12) {
        result.push_back(t1);
      }
    }
  }

  return result;
}

Box2d QuadraticBounds(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2) {
  Box2d box = Box2d::CreateEmpty(p0);
  box.addPoint(p2);

  for (const double t : QuadraticXExtrema(p0, p1, p2)) {
    box.addPoint(EvalQuadratic(p0, p1, p2, t));
  }

  for (const double t : QuadraticYExtrema(p0, p1, p2)) {
    box.addPoint(EvalQuadratic(p0, p1, p2, t));
  }

  return box;
}

Box2d CubicBounds(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2, const Vector2d& p3) {
  Box2d box = Box2d::CreateEmpty(p0);
  box.addPoint(p3);

  for (const double t : CubicXExtrema(p0, p1, p2, p3)) {
    box.addPoint(EvalCubic(p0, p1, p2, p3, t));
  }

  for (const double t : CubicYExtrema(p0, p1, p2, p3)) {
    box.addPoint(EvalCubic(p0, p1, p2, p3, t));
  }

  return box;
}

CurveNearestPoint NearestPointOnLine(const Vector2d& p0, const Vector2d& p1,
                                     const Vector2d& query) {
  const Vector2d direction = p1 - p0;
  const double lengthSquared = direction.lengthSquared();
  if (lengthSquared <= 0.0) {
    return CurveNearestPoint{.t = 0.0, .point = p0, .distanceSquared = p0.distanceSquared(query)};
  }

  const double projection = (query - p0).dot(direction) / lengthSquared;
  // INVARIANT: An overflowing direction or squared length leaves no usable projection, and scaling
  // an infinite direction by zero gives NaN. Fall back to the start point.
  if (!std::isfinite(lengthSquared) || std::isnan(projection)) {
    return CurveNearestPoint{.t = 0.0, .point = p0, .distanceSquared = p0.distanceSquared(query)};
  }

  const double t = std::clamp(projection, 0.0, 1.0);
  const Vector2d point = p0 + direction * t;
  return CurveNearestPoint{.t = t, .point = point, .distanceSquared = point.distanceSquared(query)};
}

CurveNearestPoint NearestPointOnCubic(const Vector2d& p0, const Vector2d& p1, const Vector2d& p2,
                                      const Vector2d& p3, const Vector2d& query) {
  constexpr int kSamples = 64;
  constexpr int kRefinementIterations = 24;
  const auto distanceSquaredAt = [&](double t) {
    return EvalCubic(p0, p1, p2, p3, t).distanceSquared(query);
  };

  double sampleT = 0.0;
  double sampleDistanceSquared = std::numeric_limits<double>::infinity();
  for (int i = 0; i <= kSamples; ++i) {
    const double t = static_cast<double>(i) / kSamples;
    if (const double distanceSquared = distanceSquaredAt(t);
        distanceSquared < sampleDistanceSquared) {
      sampleDistanceSquared = distanceSquared;
      sampleT = t;
    }
  }

  double lo = std::max(0.0, sampleT - 1.0 / kSamples);
  double hi = std::min(1.0, sampleT + 1.0 / kSamples);
  for (int iteration = 0; iteration < kRefinementIterations; ++iteration) {
    const double t1 = lo + (hi - lo) / 3.0;
    const double t2 = hi - (hi - lo) / 3.0;
    if (distanceSquaredAt(t1) < distanceSquaredAt(t2)) {
      hi = t2;
    } else {
      lo = t1;
    }
  }

  double t = (lo + hi) * 0.5;
  double distanceSquared = distanceSquaredAt(t);
  // INVARIANT: Ternary search needs a bracket with a single minimum, which a cubic does not
  // guarantee. Never return a worse point than the sample it started from.
  if (sampleDistanceSquared < distanceSquared) {
    t = sampleT;
    distanceSquared = sampleDistanceSquared;
  }
  return CurveNearestPoint{
      .t = t, .point = EvalCubic(p0, p1, p2, p3, t), .distanceSquared = distanceSquared};
}

}  // namespace donner
