#include "donner/lottie/LottiePathOps.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

namespace donner::lottie {
namespace {

constexpr int kArcSamples = 16;

struct Segment {
  enum class Kind : std::uint8_t { Line, Quad, Cubic };
  Kind kind = Kind::Line;
  Vector2d p0;
  Vector2d c1;
  Vector2d c2;
  Vector2d p1;
  double length = 0.0;
  std::size_t contourId = 0u;
  bool closed = false;
};

Vector2d Lerp(const Vector2d& a, const Vector2d& b, double t) {
  return a + (b - a) * t;
}

Vector2d EvalSegment(const Segment& seg, double t) {
  if (seg.kind == Segment::Kind::Line) {
    return Lerp(seg.p0, seg.p1, t);
  }
  if (seg.kind == Segment::Kind::Quad) {
    const Vector2d q0 = Lerp(seg.p0, seg.c1, t);
    const Vector2d q1 = Lerp(seg.c1, seg.p1, t);
    return Lerp(q0, q1, t);
  }
  const Vector2d a = Lerp(seg.p0, seg.c1, t);
  const Vector2d b = Lerp(seg.c1, seg.c2, t);
  const Vector2d c = Lerp(seg.c2, seg.p1, t);
  return Lerp(Lerp(a, b, t), Lerp(b, c, t), t);
}

double MeasureSegment(const Segment& seg) {
  if (seg.kind == Segment::Kind::Line) {
    return (seg.p1 - seg.p0).length();
  }
  double total = 0.0;
  Vector2d prev = seg.p0;
  for (int i = 1; i <= kArcSamples; ++i) {
    const double u = static_cast<double>(i) / static_cast<double>(kArcSamples);
    const Vector2d pt = EvalSegment(seg, u);
    total += (pt - prev).length();
    prev = pt;
  }
  return std::isfinite(total) ? total : 0.0;
}

double FindParamForLength(const Segment& seg, double targetLen) {
  if (seg.kind == Segment::Kind::Line || seg.length <= 1e-9) {
    return seg.length > 1e-9 ? std::clamp(targetLen / seg.length, 0.0, 1.0) : 0.0;
  }
  const double clamped = std::clamp(targetLen, 0.0, seg.length);
  std::array<double, kArcSamples + 1> lengths{};
  Vector2d prev = seg.p0;
  double acc = 0.0;
  for (int i = 1; i <= kArcSamples; ++i) {
    const double u = static_cast<double>(i) / static_cast<double>(kArcSamples);
    const Vector2d pt = EvalSegment(seg, u);
    acc += (pt - prev).length();
    lengths[static_cast<std::size_t>(i)] = acc;
    prev = pt;
  }
  const auto it = std::lower_bound(lengths.begin(), lengths.end(), clamped);
  const std::size_t upper =
      static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(it - lengths.begin(), 1, kArcSamples));
  const double l0 = lengths[upper - 1u];
  const double l1 = lengths[upper];
  const double local = (l1 > l0) ? (clamped - l0) / (l1 - l0) : 0.0;
  return (static_cast<double>(upper - 1u) + local) / static_cast<double>(kArcSamples);
}

Segment SliceSegmentRight(const Segment& seg, double t0) {
  if (seg.kind == Segment::Kind::Line) {
    return {Segment::Kind::Line, Lerp(seg.p0, seg.p1, t0), {}, {}, seg.p1, 0.0};
  }
  if (seg.kind == Segment::Kind::Quad) {
    const Vector2d q1 = Lerp(seg.c1, seg.p1, t0);
    const Vector2d s0 = EvalSegment(seg, t0);
    return {Segment::Kind::Quad, s0, q1, {}, seg.p1, 0.0};
  }
  const Vector2d b = Lerp(seg.c1, seg.c2, t0);
  const Vector2d c = Lerp(seg.c2, seg.p1, t0);
  const Vector2d e = Lerp(b, c, t0);
  const Vector2d s0 = EvalSegment(seg, t0);
  return {Segment::Kind::Cubic, s0, e, c, seg.p1, 0.0};
}

Segment SliceSegmentLeft(const Segment& seg, double t1) {
  if (seg.kind == Segment::Kind::Line) {
    return {Segment::Kind::Line, seg.p0, {}, {}, Lerp(seg.p0, seg.p1, t1), 0.0};
  }
  if (seg.kind == Segment::Kind::Quad) {
    const Vector2d q0 = Lerp(seg.p0, seg.c1, t1);
    const Vector2d s1 = EvalSegment(seg, t1);
    return {Segment::Kind::Quad, seg.p0, q0, {}, s1, 0.0};
  }
  const Vector2d a = Lerp(seg.p0, seg.c1, t1);
  const Vector2d b = Lerp(seg.c1, seg.c2, t1);
  const Vector2d d = Lerp(a, b, t1);
  const Vector2d s1 = EvalSegment(seg, t1);
  return {Segment::Kind::Cubic, seg.p0, a, d, s1, 0.0};
}

Segment SliceSegment(const Segment& seg, double t0, double t1) {
  if (t0 <= 0.0 && t1 >= 1.0) {
    return seg;
  }
  const Segment right = (t0 > 0.0) ? SliceSegmentRight(seg, t0) : seg;
  const double denom = 1.0 - t0;
  const double remappedT1 = denom > 1e-9 ? std::clamp((t1 - t0) / denom, 0.0, 1.0) : 1.0;
  return (t1 < 1.0) ? SliceSegmentLeft(right, remappedT1) : right;
}

void EmitSegment(PathBuilder& builder, const Segment& seg, bool& needMove) {
  if (needMove) {
    builder.moveTo(seg.p0);
    needMove = false;
  }
  if (seg.kind == Segment::Kind::Line) {
    builder.lineTo(seg.p1);
  } else if (seg.kind == Segment::Kind::Quad) {
    builder.quadTo(seg.c1, seg.p1);
  } else {
    builder.curveTo(seg.c1, seg.c2, seg.p1);
  }
}

void AppendCommandSegments(const Path::Command& cmd, std::span<const Vector2d> pts,
                           Vector2d& current, Vector2d& subpathStart, std::size_t& contourId,
                           std::size_t& contourStartIndex, std::vector<Segment>& out) {
  if (cmd.verb == Path::Verb::MoveTo) {
    if (out.size() > contourStartIndex) {
      ++contourId;
      contourStartIndex = out.size();
    }
    current = pts[cmd.pointIndex];
    subpathStart = current;
    return;
  }
  if (cmd.verb == Path::Verb::ClosePath) {
    if ((subpathStart - current).lengthSquared() > 1e-12) {
      Segment seg{Segment::Kind::Line, current, {}, {}, subpathStart, 0.0, contourId, true};
      seg.length = MeasureSegment(seg);
      out.push_back(seg);
      current = subpathStart;
    }
    for (std::size_t i = contourStartIndex; i < out.size(); ++i) {
      out[i].closed = true;
    }
    ++contourId;
    contourStartIndex = out.size();
    return;
  }
  Segment seg;
  if (cmd.verb == Path::Verb::LineTo) {
    seg = {Segment::Kind::Line, current, {}, {}, pts[cmd.pointIndex], 0.0, contourId, false};
  } else if (cmd.verb == Path::Verb::QuadTo) {
    seg = {Segment::Kind::Quad,      current, pts[cmd.pointIndex], {},
           pts[cmd.pointIndex + 1u], 0.0,     contourId,           false};
  } else {
    seg = {Segment::Kind::Cubic,     current, pts[cmd.pointIndex], pts[cmd.pointIndex + 1u],
           pts[cmd.pointIndex + 2u], 0.0,     contourId,           false};
  }
  seg.length = MeasureSegment(seg);
  if (seg.length > 1e-9) {
    out.push_back(seg);
  }
  current = seg.p1;
}

std::vector<Segment> FlattenPathToSegments(const Path& source) {
  std::vector<Segment> segments;
  const std::span<const Vector2d> pts = source.points();
  Vector2d current = Vector2d::Zero();
  Vector2d subpathStart = Vector2d::Zero();
  std::size_t contourId = 0u;
  std::size_t contourStartIndex = 0u;
  for (const Path::Command& cmd : source.commands()) {
    AppendCommandSegments(cmd, pts, current, subpathStart, contourId, contourStartIndex, segments);
  }
  return segments;
}

bool CanJoinWrappedSeam(const std::vector<Segment>& segments) {
  return !segments.empty() && segments.back().closed &&
         segments.front().contourId == segments.back().contourId &&
         (segments.back().p1 - segments.front().p0).lengthSquared() <= 1e-6;
}

std::vector<Segment> FlattenPathsWithDistinctContours(std::span<const Path> paths) {
  std::vector<Segment> combined;
  std::size_t nextContourId = 0u;
  for (const Path& p : paths) {
    std::vector<Segment> part = FlattenPathToSegments(p);
    for (Segment& seg : part) {
      seg.contourId += nextContourId;
    }
    if (!part.empty()) {
      nextContourId = part.back().contourId + 1u;
    }
    combined.insert(combined.end(), part.begin(), part.end());
  }
  return combined;
}

double TotalSegmentLength(const std::vector<Segment>& segments) {
  double total = 0.0;
  for (const Segment& seg : segments) {
    total += seg.length;
  }
  return total;
}

struct NormalizedRange {
  double start = 0.0;
  double end = 0.0;
  bool empty = true;
  bool full = false;
  bool wraps = false;
};

NormalizedRange NormalizeTrimRange(double startPercent, double endPercent, double offsetDeg) {
  if (!std::isfinite(startPercent) || !std::isfinite(endPercent) || !std::isfinite(offsetDeg)) {
    return {};
  }
  double s = std::clamp(startPercent, 0.0, 100.0) / 100.0;
  double e = std::clamp(endPercent, 0.0, 100.0) / 100.0;
  if (s > e) {
    std::swap(s, e);
  }
  const double span = e - s;
  if (span <= 1e-6) {
    return {};
  }
  if (span >= 1.0 - 1e-6) {
    return {.start = 0.0, .end = 1.0, .empty = false, .full = true, .wraps = false};
  }
  double offset = std::fmod(offsetDeg / 360.0, 1.0);
  if (offset < 0.0) {
    offset += 1.0;
  }
  double shiftedStart = std::fmod(s + offset, 1.0);
  double shiftedEnd = shiftedStart + span;
  if (shiftedEnd > 1.0) {
    return {.start = shiftedStart,
            .end = shiftedEnd - 1.0,
            .empty = false,
            .full = false,
            .wraps = true};
  }
  return {.start = shiftedStart, .end = shiftedEnd, .empty = false, .full = false, .wraps = false};
}

Segment TransformSegment(const Segment& seg, const Transform2d& measureFromLocal) {
  Segment out = seg;
  out.p0 = measureFromLocal.transformPosition(seg.p0);
  out.c1 = measureFromLocal.transformPosition(seg.c1);
  out.c2 = measureFromLocal.transformPosition(seg.c2);
  out.p1 = measureFromLocal.transformPosition(seg.p1);
  out.length = MeasureSegment(out);
  return out;
}

std::vector<Segment> TransformSegments(const std::vector<Segment>& local,
                                       const Transform2d& measureFromLocal) {
  if (measureFromLocal.isIdentity()) {
    return local;
  }
  std::vector<Segment> out;
  out.reserve(local.size());
  for (const Segment& seg : local) {
    out.push_back(TransformSegment(seg, measureFromLocal));
  }
  return out;
}

void EmitMeasuredSegmentSlice(PathBuilder& builder, const Segment& localSeg,
                              const Segment& measureSeg, double acc, double segEnd, double fromDist,
                              double toDist, bool& needMove, Vector2d& lastEnd,
                              std::optional<std::size_t>& lastContourId) {
  const double t0 = acc < fromDist ? FindParamForLength(measureSeg, fromDist - acc) : 0.0;
  const double t1 = segEnd > toDist ? FindParamForLength(measureSeg, toDist - acc) : 1.0;
  if (t1 <= t0 + 1e-6) {
    return;
  }
  // INVARIANT: Affine transforms preserve de Casteljau parameter `t`, so slicing localSeg
  // with parameters solved in measureSeg space yields exact transformed arc-length trims.
  const Segment sliced = SliceSegment(localSeg, t0, t1);
  if (!needMove &&
      (localSeg.contourId != lastContourId || (sliced.p0 - lastEnd).lengthSquared() > 1e-6)) {
    needMove = true;
  }
  EmitSegment(builder, sliced, needMove);
  lastEnd = sliced.p1;
  lastContourId = localSeg.contourId;
}

void EmitIntervalMeasured(PathBuilder& builder, const std::vector<Segment>& localSegments,
                          const std::vector<Segment>& measureSegments, double fromDist,
                          double toDist, bool& needMove, Vector2d& lastEnd,
                          std::optional<std::size_t>& lastContourId) {
  double acc = 0.0;
  for (std::size_t i = 0; i < localSegments.size(); ++i) {
    const Segment& localSeg = localSegments[i];
    const Segment& measureSeg = measureSegments[i];
    const double segEnd = acc + measureSeg.length;
    if (segEnd > fromDist && acc < toDist && measureSeg.length > 1e-9) {
      EmitMeasuredSegmentSlice(builder, localSeg, measureSeg, acc, segEnd, fromDist, toDist,
                               needMove, lastEnd, lastContourId);
    }
    acc = segEnd;
    if (acc >= toDist) {
      break;
    }
  }
}

void EmitInterval(PathBuilder& builder, const std::vector<Segment>& segments, double fromDist,
                  double toDist, bool& needMove, Vector2d& lastEnd,
                  std::optional<std::size_t>& lastContourId) {
  EmitIntervalMeasured(builder, segments, segments, fromDist, toDist, needMove, lastEnd,
                       lastContourId);
}

Path TrimSegmentsByRange(const std::vector<Segment>& segments, double totalLen,
                         const NormalizedRange& range, std::size_t maxOutputPoints) {
  if (range.empty || totalLen <= 1e-9) {
    return Path();
  }
  PathBuilder builder(maxOutputPoints);
  bool needMove = true;
  Vector2d lastEnd = Vector2d::Zero();
  std::optional<std::size_t> lastContourId;
  if (range.wraps) {
    EmitInterval(builder, segments, range.start * totalLen, totalLen, needMove, lastEnd,
                 lastContourId);
    if (!CanJoinWrappedSeam(segments)) {
      needMove = true;
    }
    EmitInterval(builder, segments, 0.0, range.end * totalLen, needMove, lastEnd, lastContourId);
  } else {
    EmitInterval(builder, segments, range.start * totalLen, range.end * totalLen, needMove, lastEnd,
                 lastContourId);
  }
  return builder.exceededMaximumPoints() ? Path() : builder.build();
}

}  // namespace

Path TrimPath(const Path& source, double startPercent, double endPercent, double offsetDeg,
              std::size_t maxOutputPoints) {
  const NormalizedRange range = NormalizeTrimRange(startPercent, endPercent, offsetDeg);
  if (range.empty || source.empty()) {
    return Path();
  }
  if (range.full) {
    return source;
  }
  const std::vector<Segment> segments = FlattenPathToSegments(source);
  return TrimSegmentsByRange(segments, TotalSegmentLength(segments), range, maxOutputPoints);
}

std::vector<Path> TrimPaths(std::span<const Path> paths, double startPercent, double endPercent,
                            double offsetDeg, bool useSharedLength, std::size_t maxOutputPoints) {
  const NormalizedRange range = NormalizeTrimRange(startPercent, endPercent, offsetDeg);
  if (range.empty || paths.empty()) {
    return {};
  }
  if (range.full) {
    return std::vector<Path>(paths.begin(), paths.end());
  }
  std::vector<Path> out;
  std::size_t remaining = maxOutputPoints;
  if (!useSharedLength) {
    out.reserve(paths.size());
    for (const Path& p : paths) {
      Path trimmed = TrimPath(p, startPercent, endPercent, offsetDeg, remaining);
      if (trimmed.points().size() > remaining) {
        return {};
      }
      remaining -= trimmed.points().size();
      if (!trimmed.empty()) {
        out.push_back(std::move(trimmed));
      }
    }
    return out;
  }
  const std::vector<Segment> combined = FlattenPathsWithDistinctContours(paths);
  Path trimmed = TrimSegmentsByRange(combined, TotalSegmentLength(combined), range, remaining);
  if (!trimmed.empty()) {
    out.push_back(std::move(trimmed));
  }
  return out;
}

Path TrimSegmentsBySubRanges(const std::vector<Segment>& localSegments,
                             const std::vector<Segment>& measureSegments, double partStart,
                             double partEnd, const NormalizedRange& range, double totalLen,
                             std::size_t maxOutputPoints) {
  if (range.empty || totalLen <= 1e-9 || partEnd <= partStart) {
    return Path();
  }
  PathBuilder builder(maxOutputPoints);
  bool needMove = true;
  Vector2d lastEnd = Vector2d::Zero();
  std::optional<std::size_t> lastContourId;
  auto emitClipped = [&](double fromDist, double toDist) {
    const double lo = std::max(fromDist, partStart) - partStart;
    const double hi = std::min(toDist, partEnd) - partStart;
    if (hi > lo + 1e-9) {
      EmitIntervalMeasured(builder, localSegments, measureSegments, lo, hi, needMove, lastEnd,
                           lastContourId);
    }
  };
  if (range.wraps) {
    // INVARIANT: Join across the wrap seam only when the contour itself is closed.
    emitClipped(range.start * totalLen, totalLen);
    if (!CanJoinWrappedSeam(localSegments)) {
      needMove = true;
    }
    emitClipped(0.0, range.end * totalLen);
  } else {
    emitClipped(range.start * totalLen, range.end * totalLen);
  }
  return builder.exceededMaximumPoints() ? Path() : builder.build();
}

bool IsContourFullyCovered(const NormalizedRange& range, double partStart, double partEnd,
                           double totalLen) {
  if (partEnd <= partStart + 1e-9 || totalLen <= 1e-9) {
    return false;
  }
  if (range.wraps) {
    return range.end * totalLen >= partEnd - 1e-6 || range.start * totalLen <= partStart + 1e-6;
  }
  return range.start * totalLen <= partStart + 1e-6 && range.end * totalLen >= partEnd - 1e-6;
}

std::vector<IndexedTrimmedPath> TrimIndexedCombinedInWindow(
    std::span<const Path> paths, std::span<const std::size_t> itemIndices,
    const NormalizedRange& range, double partOffset, double totalLengthOverride,
    const Transform2d& measureFromLocal, std::size_t maxOutputPoints) {
  std::vector<std::vector<Segment>> localParts(paths.size());
  std::vector<std::vector<Segment>> measureParts(paths.size());
  std::vector<double> starts(paths.size(), 0.0);
  std::vector<double> ends(paths.size(), 0.0);
  double cursor = partOffset;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    localParts[i] = FlattenPathToSegments(paths[i]);
    measureParts[i] = TransformSegments(localParts[i], measureFromLocal);
    starts[i] = cursor;
    cursor += TotalSegmentLength(measureParts[i]);
    ends[i] = cursor;
  }
  const double totalLen = totalLengthOverride > 0.0 ? totalLengthOverride : cursor;
  if (totalLen <= 1e-9) {
    return {};
  }
  std::vector<IndexedTrimmedPath> out;
  std::size_t remaining = maxOutputPoints;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    Path piece;
    if (IsContourFullyCovered(range, starts[i], ends[i], totalLen)) {
      if (paths[i].points().size() > remaining) {
        return {};
      }
      piece = paths[i];
    } else {
      piece = TrimSegmentsBySubRanges(localParts[i], measureParts[i], starts[i], ends[i], range,
                                      totalLen, remaining);
      if (piece.points().size() > remaining) {
        return {};
      }
    }
    remaining -= piece.points().size();
    if (!piece.empty()) {
      out.push_back(IndexedTrimmedPath{std::move(piece), itemIndices[i]});
    }
  }
  return out;
}

std::vector<IndexedTrimmedPath> TrimIndexedCombined(std::span<const Path> paths,
                                                    std::span<const std::size_t> itemIndices,
                                                    const NormalizedRange& range,
                                                    std::size_t maxOutputPoints) {
  return TrimIndexedCombinedInWindow(paths, itemIndices, range, 0.0, 0.0, Transform2d(),
                                     maxOutputPoints);
}

std::vector<IndexedTrimmedPath> TrimIndexedEachPath(std::span<const Path> paths,
                                                    std::span<const std::size_t> itemIndices,
                                                    double startPercent, double endPercent,
                                                    double offsetDeg, std::size_t maxOutputPoints) {
  std::vector<IndexedTrimmedPath> out;
  out.reserve(paths.size());
  std::size_t remaining = maxOutputPoints;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    Path trimmed = TrimPath(paths[i], startPercent, endPercent, offsetDeg, remaining);
    if (trimmed.points().size() > remaining) {
      return {};
    }
    remaining -= trimmed.points().size();
    if (!trimmed.empty()) {
      out.push_back(IndexedTrimmedPath{std::move(trimmed), itemIndices[i]});
    }
  }
  return out;
}

std::vector<IndexedTrimmedPath> TrimIndexedPaths(std::span<const Path> paths,
                                                 std::span<const std::size_t> itemIndices,
                                                 double startPercent, double endPercent,
                                                 double offsetDeg, bool useSharedLength,
                                                 std::size_t maxOutputPoints) {
  const NormalizedRange range = NormalizeTrimRange(startPercent, endPercent, offsetDeg);
  if (range.empty || paths.empty() || paths.size() != itemIndices.size()) {
    return {};
  }
  if (range.full) {
    std::vector<IndexedTrimmedPath> full;
    full.reserve(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
      full.push_back(IndexedTrimmedPath{paths[i], itemIndices[i]});
    }
    return full;
  }
  if (useSharedLength) {
    return TrimIndexedCombined(paths, itemIndices, range, maxOutputPoints);
  }
  return TrimIndexedEachPath(paths, itemIndices, startPercent, endPercent, offsetDeg,
                             maxOutputPoints);
}

double MeasurePathLength(const Path& path) {
  return TotalSegmentLength(FlattenPathToSegments(path));
}

std::vector<IndexedTrimmedPath> TrimIndexedPathsInWindow(
    std::span<const Path> paths, std::span<const std::size_t> itemIndices, double startPercent,
    double endPercent, double offsetDeg, double partOffset, double totalLength,
    std::size_t maxOutputPoints, const Transform2d& measureFromLocal) {
  const NormalizedRange range = NormalizeTrimRange(startPercent, endPercent, offsetDeg);
  if (range.empty || paths.empty() || paths.size() != itemIndices.size()) {
    return {};
  }
  if (range.full) {
    std::vector<IndexedTrimmedPath> full;
    full.reserve(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
      full.push_back(IndexedTrimmedPath{paths[i], itemIndices[i]});
    }
    return full;
  }
  return TrimIndexedCombinedInWindow(paths, itemIndices, range, partOffset, totalLength,
                                     measureFromLocal, maxOutputPoints);
}

}  // namespace donner::lottie
