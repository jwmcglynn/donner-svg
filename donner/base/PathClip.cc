#include "donner/base/PathClip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <utility>

#include "donner/base/BezierUtils.h"
#include "donner/base/SmallVector.h"

namespace donner {
namespace {

/// A line, quadratic or cubic with its start point.
struct ClipSegment {
  std::array<Vector2d, 4> points;  ///< Start, control points and end.
  std::size_t count = 2;           ///< Number of used \ref points: 2, 3 or 4.

  const Vector2d& start() const { return points[0]; }
  const Vector2d& end() const { return points[count - 1]; }
};

/// One side of the rectangle: the line on which one coordinate has the value \ref limit.
struct ClipEdge {
  double Vector2d::* coordinate;  ///< Coordinate that the edge limits.
  double limit;                   ///< Value of the coordinate on the edge.
  double outward;                 ///< 1 if larger values are outside, -1 if smaller ones are.

  /// Whether a point is inside. The edge itself is.
  bool isInside(const Vector2d& point) const { return isInside(point.*coordinate - limit); }

  /// Whether a point at a signed distance from the edge is inside.
  bool isInside(double distance) const { return distance * outward <= 0.0; }
};

std::pair<ClipSegment, ClipSegment> SplitSegment(const ClipSegment& segment, double t) {
  const auto& p = segment.points;
  if (segment.count == 2) {
    const Vector2d middle = p[0] + (p[1] - p[0]) * t;
    return {ClipSegment{{p[0], middle}, 2}, ClipSegment{{middle, p[1]}, 2}};
  }
  if (segment.count == 3) {
    const auto [left, right] = SplitQuadratic(p[0], p[1], p[2], t);
    return {ClipSegment{{left[0], left[1], left[2]}, 3},
            ClipSegment{{right[0], right[1], right[2]}, 3}};
  }
  const auto [left, right] = SplitCubic(p[0], p[1], p[2], p[3], t);
  return {ClipSegment{left, 4}, ClipSegment{right, 4}};
}

/// Curve parameters where the limited coordinate turns around, in ascending order.
SmallVector<double, 2> FindTurns(const ClipSegment& segment, const ClipEdge& edge) {
  const bool isX = edge.coordinate == &Vector2d::x;
  const auto& p = segment.points;
  SmallVector<double, 2> turns;
  if (segment.count == 3) {
    for (const double t :
         isX ? QuadraticXExtrema(p[0], p[1], p[2]) : QuadraticYExtrema(p[0], p[1], p[2])) {
      turns.push_back(t);
    }
  } else if (segment.count == 4) {
    turns = isX ? CubicXExtrema(p[0], p[1], p[2], p[3]) : CubicYExtrema(p[0], p[1], p[2], p[3]);
  }
  std::sort(turns.begin(), turns.end());
  return turns;
}

/// Signed distance of a segment from an edge, as a polynomial of the curve parameter.
struct EdgeDistance {
  double cubic = 0.0;      ///< Coefficient of t^3.
  double quadratic = 0.0;  ///< Coefficient of t^2.
  double linear = 0.0;     ///< Coefficient of t.
  double start = 0.0;      ///< Distance of the start of the segment.

  /// Distance at the parameter \p t.
  double at(double t) const { return ((cubic * t + quadratic) * t + linear) * t + start; }

  /// Derivative of the distance at the parameter \p t.
  double slopeAt(double t) const { return (3.0 * cubic * t + 2.0 * quadratic) * t + linear; }
};

/// Compute the distance of a segment from an edge.
EdgeDistance DistanceFromEdge(const ClipSegment& segment, const ClipEdge& edge) {
  std::array<double, 4> d{};
  for (std::size_t i = 0; i < segment.count; ++i) {
    d[i] = segment.points[i].*edge.coordinate - edge.limit;
  }
  if (segment.count == 2) {
    return EdgeDistance{.linear = d[1] - d[0], .start = d[0]};
  }
  const double bend = d[2] - 2.0 * d[1] + d[0];
  if (segment.count == 3) {
    return EdgeDistance{.quadratic = bend, .linear = 2.0 * (d[1] - d[0]), .start = d[0]};
  }
  return EdgeDistance{.cubic = d[3] - 3.0 * (d[2] - d[1]) - d[0],
                      .quadratic = 3.0 * bend,
                      .linear = 3.0 * (d[1] - d[0]),
                      .start = d[0]};
}

/// Find where a segment crosses an edge. The segment starts and ends on different sides of the
/// edge, and the limited coordinate never turns around on it.
/// @param segment Segment to look at.
/// @param edge Edge to cross.
/// @return Curve parameter of the crossing.
double FindCrossing(const ClipSegment& segment, const ClipEdge& edge) {
  const EdgeDistance distance = DistanceFromEdge(segment, edge);
  const double end = segment.points[segment.count - 1].*edge.coordinate - edge.limit;
  const double guess = distance.start / (distance.start - end);
  const bool startsInside = edge.isInside(distance.start);
  if (segment.count == 2) {
    return guess;
  }

  double low = 0.0;
  double high = 1.0;
  double t = guess > 0.0 && guess < 1.0 ? guess : 0.5;
  // INVARIANT: The search ends after a fixed number of steps, also for coordinates that are not
  // finite. Newton's method takes about five, and halving the range is for where it leaves it.
  for (int i = 0; i < 60; ++i) {
    const double value = distance.at(t);
    (edge.isInside(value) == startsInside ? low : high) = t;
    const double newton = t - value / distance.slopeAt(t);
    const double next = newton >= low && newton <= high ? newton : (low + high) * 0.5;
    const double step = std::abs(next - t);
    t = next;
    if (step < 1e-15) {
      break;
    }
  }
  return t;
}

/// Clips the contours of one path at one edge.
class EdgeClipper {
public:
  explicit EdgeClipper(const ClipEdge& edge) : edge_(edge) {}

  /// Add a segment of the current contour.
  void add(const ClipSegment& segment) {
    const auto used = std::span(segment.points).first(segment.count);
    const auto inside = std::ranges::count_if(
        used, [this](const Vector2d& point) { return edge_.isInside(point); });
    // INVARIANT: A curve stays within the hull of its points, so if they are all on one side of the
    // edge, so is the curve.
    if (inside == static_cast<std::ptrdiff_t>(segment.count)) {
      emit(segment);
      return;
    }
    if (inside == 0) {
      return;
    }

    ClipSegment rest = segment;
    double restStart = 0.0;
    for (const double turn : FindTurns(segment, edge_)) {
      if (turn <= restStart || turn >= 1.0) {
        continue;
      }
      auto [piece, remainder] = SplitSegment(rest, (turn - restStart) / (1.0 - restStart));
      addMonotone(piece);
      rest = remainder;
      restStart = turn;
    }
    addMonotone(rest);
  }

  /// End the current contour.
  void finishContour() {
    if (contourOpen_) {
      builder_.closePath();
      contourOpen_ = false;
    }
  }

  Path build() { return builder_.build(); }

private:
  /// Add a segment along which the limited coordinate never turns around, so that it crosses the
  /// edge at most once.
  void addMonotone(const ClipSegment& segment) {
    const bool startsInside = edge_.isInside(segment.start());
    if (startsInside == edge_.isInside(segment.end())) {
      if (startsInside) {
        emit(segment);
      }
      return;
    }

    auto [left, right] = SplitSegment(segment, FindCrossing(segment, edge_));
    ClipSegment& kept = startsInside ? left : right;
    // INVARIANT: The crossing lies exactly on the edge, so that the connection to the next crossing
    // runs along it.
    kept.points[startsInside ? kept.count - 1 : 0].*edge_.coordinate = edge_.limit;
    emit(kept);
  }

  /// Append a segment that is inside. If it does not start where the last one ended, the contour
  /// was outside in between, and a line along the edge takes the place of that part.
  void emit(const ClipSegment& segment) {
    if (!contourOpen_) {
      builder_.moveTo(segment.start());
      contourOpen_ = true;
    } else if (current_ != segment.start()) {
      builder_.lineTo(segment.start());
    }
    const auto& p = segment.points;
    switch (segment.count) {
      case 2: builder_.lineTo(p[1]); break;
      case 3: builder_.quadTo(p[1], p[2]); break;
      default: builder_.curveTo(p[1], p[2], p[3]); break;
    }
    current_ = segment.end();
  }

  ClipEdge edge_;
  PathBuilder builder_;
  Vector2d current_;
  bool contourOpen_ = false;
};

Path ClipPathToEdge(const Path& path, const ClipEdge& edge) {
  EdgeClipper clipper(edge);
  Vector2d start;
  Vector2d current;
  const auto finishContour = [&] {
    if (current != start) {
      clipper.add(ClipSegment{{current, start}, 2});
    }
    clipper.finishContour();
    current = start;
  };
  path.forEach([&](Path::Verb verb, std::span<const Vector2d> points) {
    if (verb == Path::Verb::MoveTo) {
      finishContour();
      start = points[0];
      current = start;
    } else if (verb == Path::Verb::ClosePath) {
      finishContour();
    } else {
      ClipSegment segment{{current}, points.size() + 1};
      std::ranges::copy(points, segment.points.begin() + 1);
      clipper.add(segment);
      current = segment.end();
    }
  });
  finishContour();
  return clipper.build();
}

}  // namespace

bool RectContainsPath(const Box2d& rect, const Path& path) {
  return std::ranges::all_of(path.points(), [&rect](const Vector2d& point) {
    return point.x >= rect.topLeft.x && point.x <= rect.bottomRight.x &&
           point.y >= rect.topLeft.y && point.y <= rect.bottomRight.y;
  });
}

Path ClipPathToRect(const Path& path, const Box2d& rect) {
  if (RectContainsPath(rect, path)) {
    return path;
  }

  const std::array<ClipEdge, 4> edges = {{
      {&Vector2d::x, rect.topLeft.x, -1.0},
      {&Vector2d::x, rect.bottomRight.x, 1.0},
      {&Vector2d::y, rect.topLeft.y, -1.0},
      {&Vector2d::y, rect.bottomRight.y, 1.0},
  }};
  Path clipped = path;
  for (const ClipEdge& edge : edges) {
    clipped = ClipPathToEdge(clipped, edge);
  }
  return clipped;
}

}  // namespace donner
