#pragma once

/// @file shaders/Gradient.h
/// @brief Base gradient data and gradient stop type.

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

#include "tiny_skia/Color.h"
#include "tiny_skia/Point.h"
#include "tiny_skia/pipeline/Pipeline.h"

namespace tiny_skia {

/// @internal
constexpr float kDegenerateThreshold = 1.0f / (1 << 15);

/// A color stop in a gradient.
struct GradientStop {
  NormalizedF32 position; ///< Position along the gradient [0,1].
  Color color;            ///< Color at this position.

  /// Creates a stop, clamping position to [0,1].
  static GradientStop create(float position, Color color) {
    return GradientStop{NormalizedF32::newClamped(position), color};
  }

  friend bool operator==(const GradientStop&, const GradientStop&) = default;
};

/// @internal
/// Base gradient data shared by all gradient types.
class Gradient {
 public:
  Gradient(std::vector<GradientStop> stops, SpreadMode tileMode, Transform transform,
           Transform pointsToUnit);

  [[nodiscard]] bool colorsAreOpaque() const { return colorsAreOpaque_; }

  [[nodiscard]] bool pushStages(
      pipeline::RasterPipelineBuilder& p, ColorSpace cs,
      const std::function<void(pipeline::RasterPipelineBuilder&)>& pushStagesPre,
      const std::function<void(pipeline::RasterPipelineBuilder&)>& pushStagesPost) const;

  /// Attempts to emit a single fused stage for 2-stop Pad linear gradients that interpolate colors
  /// as stored.
  /// Returns true if fused stage was emitted, false if caller should use normal path.
  [[nodiscard]] bool tryPushFusedLinear2Stop(pipeline::RasterPipelineBuilder& p,
                                             ColorSpace cs) const;

  /// Attempts to emit a single fused stage for 2-stop Pad radial gradients that interpolate colors
  /// as stored.
  /// Returns true if fused stage was emitted, false if caller should use normal path.
  [[nodiscard]] bool tryPushFusedRadial2Stop(pipeline::RasterPipelineBuilder& p,
                                             ColorSpace cs) const;

  void applyOpacity(float opacity);

  /// Selects whether colors interpolate in linear light rather than as stored. The stops are sRGB
  /// either way: they are decoded before the interpolation and its result is encoded again.
  void setLinearLight(bool linearLight) { linearLight_ = linearLight; }

  /// Returns the color stops, in the order the pipeline stages read them.
  [[nodiscard]] std::span<const GradientStop> stops() const { return stops_; }

  /// Returns the bytes the stop list occupies, for a caller that bounds how much gradient
  /// state it keeps.
  [[nodiscard]] std::size_t stopsByteSize() const { return stops_.size() * sizeof(GradientStop); }

  /// Two gradients compare equal when every value the pipeline stages read from them is equal,
  /// which is what lets a caller decide that a shader it built earlier still describes the
  /// paint it wants now. Floats compare with IEEE semantics: a stop or transform holding a NaN
  /// is never equal even to itself, so such a gradient is never reused, and positive and
  /// negative zero compare equal, which the stages cannot distinguish either. An unequal
  /// result is at worst a missed reuse.
  friend bool operator==(const Gradient&, const Gradient&) = default;

  Transform transform;

 private:
  /// The color space the stops are decoded from before they interpolate, for a paint in \p cs.
  [[nodiscard]] ColorSpace stopSpace(ColorSpace cs) const {
    return linearLight_ ? ColorSpace::FullSRGBGamma : cs;
  }

  /// Encodes colors interpolated in linear light as sRGB and decodes them for a paint in \p cs, as
  /// any other source color is. Does nothing for a gradient that interpolates colors as stored.
  void pushLinearLightEncoding(pipeline::RasterPipelineBuilder& p, ColorSpace cs) const;

  std::vector<GradientStop> stops_;
  SpreadMode tileMode_ = SpreadMode::Pad;
  Transform pointsToUnit_;
  bool colorsAreOpaque_ = true;
  bool hasUniformStops_ = true;
  bool linearLight_ = false;
};

}  // namespace tiny_skia
