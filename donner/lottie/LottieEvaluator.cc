#include "donner/lottie/LottieEvaluator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace donner::lottie {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kCubicBezierIterations = 16;
constexpr int kSpatialSamples = 32;

double DegreesToRadians(double degrees) {
  return degrees * (kPi / 180.0);
}

bool IsFiniteTransform(const Transform2d& destFromSource) {
  for (double entry : destFromSource.data) {
    if (!std::isfinite(entry)) {
      return false;
    }
  }
  return true;
}

double SampleCubic1d(double u, double p1, double p2) {
  const double inv = 1.0 - u;
  return 3.0 * inv * inv * u * p1 + 3.0 * inv * u * u * p2 + u * u * u;
}

double SampleCubicSlope1d(double u, double p1, double p2) {
  const double inv = 1.0 - u;
  return 3.0 * inv * inv * p1 + 6.0 * inv * u * (p2 - p1) + 3.0 * u * u * (1.0 - p2);
}

double LerpDouble(double a, double b, double t) {
  if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(t)) {
    return std::isfinite(a) ? a : 0.0;
  }
  const double result = a * (1.0 - t) + b * t;
  return std::isfinite(result) ? result : (t < 0.5 ? a : b);
}

Vector2d LerpVector2(const Vector2d& a, const Vector2d& b, double t) {
  return Vector2d(LerpDouble(a.x, b.x, t), LerpDouble(a.y, b.y, t));
}

template <typename T>
struct SegmentLookup {
  const Keyframe<T>* from = nullptr;
  const Keyframe<T>* to = nullptr;
  const T* value = nullptr;
  double rawT = 0.0;
  double easedT = 0.0;
};

template <typename T>
std::size_t FindSegmentStartIndex(const std::vector<Keyframe<T>>& keyframes, double frame) {
  std::size_t lo = 0;
  std::size_t hi = keyframes.size() - 1u;
  while (lo + 1u < hi) {
    const std::size_t mid = lo + (hi - lo) / 2u;
    if (keyframes[mid].timeFrame <= frame) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return lo;
}

template <typename T>
SegmentLookup<T> LookupKeyframeSegment(const Property<T>& prop, double frame) {
  if (!prop.animated || prop.keyframes.empty() || !std::isfinite(frame)) {
    return {.value = &prop.initialValue()};
  }
  const auto& kfs = prop.keyframes;
  if (frame <= kfs.front().timeFrame || kfs.size() == 1u) {
    return {.value = &kfs.front().startValue};
  }
  if (frame >= kfs.back().timeFrame) {
    return {.value = &kfs.back().startValue};
  }
  const std::size_t idx = FindSegmentStartIndex(kfs, frame);
  const Keyframe<T>& from = kfs[idx];
  const Keyframe<T>& to = kfs[idx + 1u];
  const double span = to.timeFrame - from.timeFrame;
  if (from.hold || span <= 0.0 || !std::isfinite(span)) {
    return {.value = &from.startValue};
  }
  const double rawT = std::clamp((frame - from.timeFrame) / span, 0.0, 1.0);
  return {
      .from = &from,
      .to = &to,
      .rawT = rawT,
      .easedT = SolveCubicBezierEase(rawT, from.easeOut, from.easeIn),
  };
}

template <typename T>
const T& SegmentEndValue(const Keyframe<T>& /*from*/, const Keyframe<T>& to) {
  // SPEC: Explicit next keyframe `s` takes precedence over deprecated `e` (already inherited in
  // FinalizeKeyframes when `s` was omitted).
  return to.startValue;
}

Vector2d EvalSpatialCubic(const Vector2d& p0, const Vector2d& c1, const Vector2d& c2,
                          const Vector2d& p3, double u) {
  const double inv = 1.0 - u;
  return p0 * (inv * inv * inv) + c1 * (3.0 * inv * inv * u) + c2 * (3.0 * inv * u * u) +
         p3 * (u * u * u);
}

Vector2d InterpolateSpatial(const Vector2d& start, const Vector2d& end, const Vector2d& outTan,
                            const Vector2d& inTan, double t) {
  const Vector2d c1 = start + outTan;
  const Vector2d c2 = end + inTan;
  std::array<double, kSpatialSamples + 1> lengths{};
  Vector2d prev = start;
  double total = 0.0;
  for (int i = 1; i <= kSpatialSamples; ++i) {
    const double u = static_cast<double>(i) / static_cast<double>(kSpatialSamples);
    const Vector2d pt = EvalSpatialCubic(start, c1, c2, end, u);
    total += (pt - prev).length();
    lengths[static_cast<std::size_t>(i)] = total;
    prev = pt;
  }
  if (total <= 1e-9 || !std::isfinite(total)) {
    return LerpVector2(start, end, t);
  }
  const double targetLen = std::clamp(t, 0.0, 1.0) * total;
  const auto it = std::lower_bound(lengths.begin(), lengths.end(), targetLen);
  const std::size_t upper = static_cast<std::size_t>(
      std::clamp<std::ptrdiff_t>(it - lengths.begin(), 1, kSpatialSamples));
  const double l0 = lengths[upper - 1u];
  const double l1 = lengths[upper];
  const double local = (l1 > l0) ? (targetLen - l0) / (l1 - l0) : 0.0;
  const double u = (static_cast<double>(upper - 1u) + local) / static_cast<double>(kSpatialSamples);
  return EvalSpatialCubic(start, c1, c2, end, u);
}

double IterateCubicBezierRoot(double t, double x1, double x2) {
  double lo = 0.0;
  double hi = 1.0;
  double u = t;
  for (int i = 0; i < kCubicBezierIterations; ++i) {
    const double err = SampleCubic1d(u, x1, x2) - t;
    if (std::abs(err) < 1e-6) {
      break;
    }
    if (err < 0.0) {
      lo = u;
    } else {
      hi = u;
    }
    const double slope = SampleCubicSlope1d(u, x1, x2);
    const double candidate = (std::abs(slope) > 1e-6) ? (u - err / slope) : -1.0;
    u = (candidate > lo && candidate < hi) ? candidate : 0.5 * (lo + hi);
  }
  return u;
}

double FiniteOr(double value, double fallback) {
  return std::isfinite(value) ? value : fallback;
}

}  // namespace

double SolveCubicBezierEase(double t, const Vector2d& easeOut, const Vector2d& easeIn) {
  if (!std::isfinite(t) || t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  const double x1 = std::clamp(FiniteOr(easeOut.x, 0.0), 0.0, 1.0);
  const double x2 = std::clamp(FiniteOr(easeIn.x, 1.0), 0.0, 1.0);
  const double y1 = FiniteOr(easeOut.y, 0.0);
  const double y2 = FiniteOr(easeIn.y, 1.0);
  if (std::abs(x1 - y1) < 1e-9 && std::abs(x2 - y2) < 1e-9) {
    return t;
  }
  const double result = SampleCubic1d(IterateCubicBezierRoot(t, x1, x2), y1, y2);
  return std::isfinite(result) ? result : t;
}

double EvaluateScalar(const Property<double>& prop, double frame) {
  const SegmentLookup<double> seg = LookupKeyframeSegment(prop, frame);
  if (seg.value != nullptr) {
    return std::isfinite(*seg.value) ? *seg.value : 0.0;
  }
  const double endVal = SegmentEndValue(*seg.from, *seg.to);
  const double out = LerpDouble(seg.from->startValue, endVal, seg.easedT);
  return std::isfinite(out) ? out : seg.from->startValue;
}

template <typename T>
double ResolveChannelEase(const SegmentLookup<T>& seg, const std::optional<Vector2d>& outHandle,
                          const std::optional<Vector2d>& inHandle) {
  if (!outHandle.has_value() && !inHandle.has_value()) {
    return seg.easedT;
  }
  return SolveCubicBezierEase(seg.rawT, outHandle.value_or(seg.from->easeOut),
                              inHandle.value_or(seg.from->easeIn));
}

Vector2d EvaluateVector2(const Property<Vector2d>& prop, double frame) {
  const SegmentLookup<Vector2d> seg = LookupKeyframeSegment(prop, frame);
  if (seg.value != nullptr) {
    return *seg.value;
  }
  const Vector2d& start = seg.from->startValue;
  const Vector2d& end = SegmentEndValue(*seg.from, *seg.to);
  const Vector2d outTan = seg.from->spatialOut.value_or(Vector2d::Zero());
  const Vector2d inTan = seg.from->spatialIn.value_or(Vector2d::Zero());
  if (outTan.lengthSquared() > 1e-12 || inTan.lengthSquared() > 1e-12) {
    return InterpolateSpatial(start, end, outTan, inTan, seg.easedT);
  }
  const double tY = ResolveChannelEase(seg, seg.from->easeOutY, seg.from->easeInY);
  return Vector2d(LerpDouble(start.x, end.x, seg.easedT), LerpDouble(start.y, end.y, tY));
}

Color4d EvaluateColor(const Property<Color4d>& prop, double frame) {
  const SegmentLookup<Color4d> seg = LookupKeyframeSegment(prop, frame);
  if (seg.value != nullptr) {
    return *seg.value;
  }
  const Color4d& a = seg.from->startValue;
  const Color4d& b = SegmentEndValue(*seg.from, *seg.to);
  const double tG = ResolveChannelEase(seg, seg.from->easeOutY, seg.from->easeInY);
  const double tB = ResolveChannelEase(seg, seg.from->easeOutZ, seg.from->easeInZ);
  const double tA = ResolveChannelEase(seg, seg.from->easeOutW, seg.from->easeInW);
  return Color4d{LerpDouble(a.r, b.r, seg.easedT), LerpDouble(a.g, b.g, tG),
                 LerpDouble(a.b, b.b, tB), LerpDouble(a.a, b.a, tA)};
}

BezierShape EvaluateBezier(const Property<BezierShape>& prop, double frame) {
  const SegmentLookup<BezierShape> seg = LookupKeyframeSegment(prop, frame);
  if (seg.value != nullptr) {
    return *seg.value;
  }
  const BezierShape& a = seg.from->startValue;
  const BezierShape& b = SegmentEndValue(*seg.from, *seg.to);
  if (a.vertices.size() != b.vertices.size()) {
    return a;
  }
  BezierShape out;
  out.closed = a.closed;
  out.vertices.resize(a.vertices.size());
  out.inTangents.resize(a.vertices.size());
  out.outTangents.resize(a.vertices.size());
  for (std::size_t i = 0; i < a.vertices.size(); ++i) {
    out.vertices[i] = LerpVector2(a.vertices[i], b.vertices[i], seg.easedT);
    const Vector2d aIn = i < a.inTangents.size() ? a.inTangents[i] : Vector2d::Zero();
    const Vector2d bIn = i < b.inTangents.size() ? b.inTangents[i] : Vector2d::Zero();
    const Vector2d aOut = i < a.outTangents.size() ? a.outTangents[i] : Vector2d::Zero();
    const Vector2d bOut = i < b.outTangents.size() ? b.outTangents[i] : Vector2d::Zero();
    out.inTangents[i] = LerpVector2(aIn, bIn, seg.easedT);
    out.outTangents[i] = LerpVector2(aOut, bOut, seg.easedT);
  }
  return out;
}

std::vector<double> EvaluateDoubles(const Property<std::vector<double>>& prop, double frame) {
  const SegmentLookup<std::vector<double>> seg = LookupKeyframeSegment(prop, frame);
  if (seg.value != nullptr) {
    return *seg.value;
  }
  const std::vector<double>& a = seg.from->startValue;
  const std::vector<double>& b = SegmentEndValue(*seg.from, *seg.to);
  if (a.size() != b.size()) {
    return a;
  }
  std::vector<double> out(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    out[i] = LerpDouble(a[i], b[i], seg.easedT);
  }
  return out;
}

namespace {

Vector2d EvaluatePosition(const TransformProps& props, double frame) {
  return props.splitPosition ? Vector2d(EvaluateScalar(props.positionX, frame),
                                        EvaluateScalar(props.positionY, frame))
                             : EvaluateVector2(props.position, frame);
}

Transform2d ApplySkew(Transform2d parentFromLocal, double skewRad, double skewAxisRad) {
  if (std::abs(skewRad) > 1e-9) {
    // SPEC: Match lottie-web skewFromAxis: rotate(+axis), shear(-skew), rotate(-axis).
    parentFromLocal = parentFromLocal * Transform2d::Rotate(skewAxisRad) *
                      Transform2d::SkewX(-skewRad) * Transform2d::Rotate(-skewAxisRad);
  }
  return parentFromLocal;
}

double ApplyFractionalScaleStep(double value, double scale, double frac) {
  if (std::abs(frac) <= 1e-12) {
    return value;
  }
  const double step = 1.0 + (scale - 1.0) * std::abs(frac);
  if (frac > 0.0) {
    return value * step;
  }
  return std::abs(step) > 1e-12 ? (value / step) : 0.0;
}

double RepeaterScaleFactor(double scale, double offset, double copyIndex) {
  if (!std::isfinite(scale) || !std::isfinite(offset) || !std::isfinite(copyIndex)) {
    return 1.0;
  }
  const double baseWhole = std::trunc(offset);
  const double baseFrac = offset - baseWhole;
  const double totalWhole = baseWhole + copyIndex;
  double result = 1.0;
  if (std::abs(totalWhole) > 0.0) {
    if (std::abs(scale) <= 1e-12) {
      return 0.0;
    }
    result = std::pow(scale, totalWhole);
    if (!std::isfinite(result)) {
      return 1.0;
    }
  }
  result = ApplyFractionalScaleStep(result, scale, baseFrac);
  return std::isfinite(result) ? result : 1.0;
}

}  // namespace

Transform2d EvaluateTransform(const TransformProps& props, double frame) {
  const Vector2d anchor = EvaluateVector2(props.anchor, frame);
  const Vector2d position = EvaluatePosition(props, frame);
  const Vector2d scalePercent = EvaluateVector2(props.scale, frame);
  const double rotationRad = DegreesToRadians(EvaluateScalar(props.rotationDeg, frame));
  const double skewRad =
      DegreesToRadians(std::clamp(EvaluateScalar(props.skewDeg, frame), -89.0, 89.0));
  const double skewAxisRad = DegreesToRadians(EvaluateScalar(props.skewAxisDeg, frame));

  Transform2d parentFromLocal = Transform2d::Translate(-anchor.x, -anchor.y) *
                                Transform2d::Scale(scalePercent.x / 100.0, scalePercent.y / 100.0);
  parentFromLocal = ApplySkew(parentFromLocal, skewRad, skewAxisRad) *
                    Transform2d::Rotate(rotationRad) *
                    Transform2d::Translate(position.x, position.y);
  return IsFiniteTransform(parentFromLocal) ? parentFromLocal : Transform2d();
}

Transform2d EvaluateRepeaterCopyTransform(const TransformProps& props, double frame, double offset,
                                          double copyIndex) {
  const double copyFactor = offset + copyIndex;
  const Vector2d anchor = EvaluateVector2(props.anchor, frame);
  const Vector2d position = EvaluatePosition(props, frame) * copyFactor;
  const Vector2d scalePercent = EvaluateVector2(props.scale, frame);
  const double scaleX = RepeaterScaleFactor(scalePercent.x / 100.0, offset, copyIndex);
  const double scaleY = RepeaterScaleFactor(scalePercent.y / 100.0, offset, copyIndex);
  const double rotationRad =
      DegreesToRadians(EvaluateScalar(props.rotationDeg, frame) * copyFactor);
  const double skewDeg = std::clamp(EvaluateScalar(props.skewDeg, frame) * copyFactor, -89.0, 89.0);
  const double skewAxisRad = DegreesToRadians(EvaluateScalar(props.skewAxisDeg, frame));

  // SPEC: Repeaters rotate before scaling around anchor, then restore anchor before position.
  Transform2d parentFromCopy = Transform2d::Translate(-anchor.x, -anchor.y) *
                               Transform2d::Rotate(rotationRad) *
                               Transform2d::Scale(scaleX, scaleY);
  parentFromCopy = ApplySkew(parentFromCopy, DegreesToRadians(skewDeg), skewAxisRad) *
                   Transform2d::Translate(anchor.x, anchor.y) *
                   Transform2d::Translate(position.x, position.y);
  return IsFiniteTransform(parentFromCopy) ? parentFromCopy : Transform2d();
}

Transform2d EvaluateRepeaterCopyTransform(const TransformProps& props, double frame,
                                          double copyFactor) {
  return EvaluateRepeaterCopyTransform(props, frame, copyFactor, 0.0);
}

double EvaluateOpacity(const TransformProps& props, double frame) {
  return std::clamp(EvaluateScalar(props.opacityPercent, frame) / 100.0, 0.0, 1.0);
}

}  // namespace donner::lottie
