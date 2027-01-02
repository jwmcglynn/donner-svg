#include "donner/engine/particles/ParticleTypes.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace donner::engine {

namespace {

bool IsFinite(double v) {
  return std::isfinite(v);
}

bool IsFiniteColor(const ParticleColor& c) {
  return std::isfinite(c.r) && std::isfinite(c.g) && std::isfinite(c.b) && std::isfinite(c.a);
}

std::optional<int> ParseHexDigit(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  if (ch >= 'A' && ch <= 'F') {
    return 10 + (ch - 'A');
  }
  return std::nullopt;
}

std::optional<std::uint8_t> ParseHexByte(char hi, char lo) {
  const std::optional<int> h = ParseHexDigit(hi);
  const std::optional<int> l = ParseHexDigit(lo);
  if (!h || !l) {
    return std::nullopt;
  }
  return static_cast<std::uint8_t>((*h << 4) | *l);
}

Expected<void, ParticleError> ValidateEmissionModule(const EmissionModule& emission) {
  if (auto r = emission.rateOverTime.validate(); !r) {
    return r;
  }
  if (auto r = emission.rateOverDistance.validate(); !r) {
    return r;
  }
  if (emission.bursts.size() > ParticleLimits::kMaxBurstsPerEmitter) {
    return Unexpected(
        ParticleError{ParticleError::Code::LimitExceeded, "Too many bursts on emitter"});
  }
  for (const Burst& burst : emission.bursts) {
    if (!IsFinite(burst.time) || burst.time < 0.0 || !IsFinite(burst.interval) ||
        burst.interval < 0.0 || !IsFinite(burst.probability) || burst.probability < 0.0 ||
        burst.probability > 1.0) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Invalid burst timing or probability"});
    }
    if (burst.minCount > burst.maxCount || burst.maxCount > ParticleLimits::kMaxBurstCount) {
      return Unexpected(
          ParticleError{ParticleError::Code::LimitExceeded, "Burst count invalid or exceeds cap"});
    }
  }
  return {};
}

Expected<void, ParticleError> ValidateShapeModule(const ShapeModule& shape) {
  if (!IsFinite(shape.radius) || shape.radius < 0.0 || !IsFinite(shape.angleDegrees) ||
      shape.angleDegrees < 0.0 || shape.angleDegrees > 180.0 || !IsFinite(shape.arcDegrees) ||
      shape.arcDegrees < 0.0 || shape.arcDegrees > 360.0 || !IsFinite(shape.length) ||
      shape.length < 0.0 || !IsFinite(shape.boxSize.x) || !IsFinite(shape.boxSize.y) ||
      shape.boxSize.x < 0.0 || shape.boxSize.y < 0.0 || !IsFinite(shape.randomDirectionAmount) ||
      shape.randomDirectionAmount < 0.0 || shape.randomDirectionAmount > 1.0) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Invalid shape module parameter"});
  }
  return {};
}

Expected<void, ParticleError> ValidateOverLifetimeModules(const EmitterDescription& emitter) {
  if (auto r = emitter.velocityOverLifetime.x.validate(); !r) {
    return r;
  }
  if (auto r = emitter.velocityOverLifetime.y.validate(); !r) {
    return r;
  }
  if (auto r = emitter.velocityOverLifetime.radial.validate(); !r) {
    return r;
  }
  if (auto r = emitter.limitVelocityOverLifetime.limit.validate(); !r) {
    return r;
  }
  if (!IsFinite(emitter.limitVelocityOverLifetime.dampen) ||
      emitter.limitVelocityOverLifetime.dampen < 0.0 ||
      emitter.limitVelocityOverLifetime.dampen > 1.0) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Invalid limit-velocity dampen value"});
  }
  if (auto r = emitter.sizeOverLifetime.curve.validate(); !r) {
    return r;
  }
  if (auto r = emitter.rotationOverLifetime.angularVelocity.validate(); !r) {
    return r;
  }
  if (auto r = emitter.colorOverLifetime.gradient.validate(); !r) {
    return r;
  }
  return {};
}

Expected<void, ParticleError> ValidateExtraModules(const EmitterDescription& emitter) {
  if (auto r = emitter.noise.strength.validate(); !r) {
    return r;
  }
  if (!IsFinite(emitter.noise.frequency) || emitter.noise.frequency < 0.0 ||
      !IsFinite(emitter.noise.scrollSpeed) || emitter.noise.octaves == 0 ||
      emitter.noise.octaves > ParticleLimits::kMaxNoiseOctaves ||
      !IsFinite(emitter.noise.positionAmount) || !IsFinite(emitter.noise.rotationAmount) ||
      !IsFinite(emitter.noise.sizeAmount)) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Invalid noise module parameter"});
  }
  if (emitter.textureSheet.tilesX == 0 || emitter.textureSheet.tilesY == 0 ||
      emitter.textureSheet.tilesX > ParticleLimits::kMaxTextureSheetTiles ||
      emitter.textureSheet.tilesY > ParticleLimits::kMaxTextureSheetTiles ||
      !IsFinite(emitter.textureSheet.cycles) || emitter.textureSheet.cycles < 0.0) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Invalid texture sheet grid or cycle count"});
  }
  if (auto r = emitter.textureSheet.frameOverTime.validate(); !r) {
    return r;
  }
  if (auto r = emitter.textureSheet.startFrame.validate(); !r) {
    return r;
  }
  if (emitter.subEmitters.size() > ParticleLimits::kMaxSubEmittersPerEmitter) {
    return Unexpected(
        ParticleError{ParticleError::Code::LimitExceeded, "Too many sub-emitters on emitter"});
  }
  for (const SubEmitterEntry& sub : emitter.subEmitters) {
    if (!IsFinite(sub.emitProbability) || sub.emitProbability < 0.0 || sub.emitProbability > 1.0 ||
        sub.emitCount > ParticleLimits::kMaxBurstCount) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Invalid sub-emitter parameters"});
    }
  }
  if (!IsFinite(emitter.trails.ratio) || emitter.trails.ratio < 0.0 || emitter.trails.ratio > 1.0 ||
      !IsFinite(emitter.trails.minVertexDistance) || emitter.trails.minVertexDistance < 0.0 ||
      emitter.trails.maxPointsPerParticle > ParticleLimits::kMaxTrailPointsPerParticle) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Invalid trails module parameter"});
  }
  if (auto r = emitter.trails.lifetime.validate(); !r) {
    return r;
  }
  if (auto r = emitter.trails.widthOverTrail.validate(); !r) {
    return r;
  }
  if (auto r = emitter.trails.colorOverLifetime.validate(); !r) {
    return r;
  }
  if (auto r = emitter.trails.colorOverTrail.validate(); !r) {
    return r;
  }
  return {};
}

}  // namespace

std::ostream& operator<<(std::ostream& os, ParticleError::Code code) {
  switch (code) {
    case ParticleError::Code::InvalidSyntax: return os << "InvalidSyntax";
    case ParticleError::Code::InvalidValue: return os << "InvalidValue";
    case ParticleError::Code::LimitExceeded: return os << "LimitExceeded";
    case ParticleError::Code::UnsupportedFeature: return os << "UnsupportedFeature";
    case ParticleError::Code::IoError: return os << "IoError";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, const ParticleError& error) {
  return os << "ParticleError(" << error.code << ", offset=" << error.offset << ": "
            << error.message << ")";
}

Expected<ParticleColor, ParticleError> ParticleColor::FromHex(std::string_view hex) {
  if (hex.empty() || hex.front() != '#') {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidSyntax, "Color hex string must start with '#'"});
  }
  const std::string_view digits = hex.substr(1);
  if (digits.size() == 3 || digits.size() == 4) {
    const auto r = ParseHexDigit(digits[0]);
    const auto g = ParseHexDigit(digits[1]);
    const auto b = ParseHexDigit(digits[2]);
    const std::optional<int> a = digits.size() == 4 ? ParseHexDigit(digits[3]) : std::optional<int>(15);
    if (!r || !g || !b || !a) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidSyntax, "Invalid hex digit in color"});
    }
    return ParticleColor(static_cast<float>(*r * 17) / 255.0f, static_cast<float>(*g * 17) / 255.0f,
                         static_cast<float>(*b * 17) / 255.0f,
                         static_cast<float>(*a * 17) / 255.0f);
  }
  if (digits.size() == 6 || digits.size() == 8) {
    const auto r = ParseHexByte(digits[0], digits[1]);
    const auto g = ParseHexByte(digits[2], digits[3]);
    const auto b = ParseHexByte(digits[4], digits[5]);
    const std::optional<std::uint8_t> a =
        digits.size() == 8 ? ParseHexByte(digits[6], digits[7]) : std::optional<std::uint8_t>(255);
    if (!r || !g || !b || !a) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidSyntax, "Invalid hex byte in color"});
    }
    return FromRgba(css::RGBA(*r, *g, *b, *a));
  }
  return Unexpected(
      ParticleError{ParticleError::Code::InvalidSyntax, "Hex color must have 3, 4, 6, or 8 digits"});
}

css::RGBA ParticleColor::toRgba() const {
  return css::RGBA(css::RoundToChannel(static_cast<double>(r) * 255.0),
                   css::RoundToChannel(static_cast<double>(g) * 255.0),
                   css::RoundToChannel(static_cast<double>(b) * 255.0),
                   css::RoundToChannel(static_cast<double>(a) * 255.0));
}

ParticleColor ParticleColor::Lerp(const ParticleColor& a, const ParticleColor& b, double t) {
  const float u = static_cast<float>(std::clamp(t, 0.0, 1.0));
  return ParticleColor(a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u,
                       a.a + (b.a - a.a) * u);
}

ParticleColor ParticleColor::Multiply(const ParticleColor& a, const ParticleColor& b) {
  return ParticleColor(a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a);
}

std::ostream& operator<<(std::ostream& os, const ParticleColor& color) {
  return os << "ParticleColor(" << color.r << ", " << color.g << ", " << color.b << ", " << color.a
            << ")";
}

AnimationCurve AnimationCurve::Constant(double value) {
  AnimationCurve curve;
  curve.keys = {CurveKeyframe{.time = 0.0, .value = value, .linear = true},
                CurveKeyframe{.time = 1.0, .value = value, .linear = true}};
  return curve;
}

AnimationCurve AnimationCurve::Linear(double startValue, double endValue) {
  AnimationCurve curve;
  curve.keys = {CurveKeyframe{.time = 0.0, .value = startValue, .linear = true},
                CurveKeyframe{.time = 1.0, .value = endValue, .linear = true}};
  return curve;
}

double AnimationCurve::evaluate(double t) const {
  if (keys.empty()) {
    return 0.0;
  }
  const double clampedT = std::clamp(t, 0.0, 1.0);
  if (clampedT <= keys.front().time || keys.size() == 1) {
    return keys.front().value;
  }
  if (clampedT >= keys.back().time) {
    return keys.back().value;
  }

  const auto it = std::upper_bound(
      keys.begin(), keys.end(), clampedT,
      [](double value, const CurveKeyframe& key) { return value < key.time; });
  const std::size_t rightIndex = static_cast<std::size_t>(it - keys.begin());
  const CurveKeyframe& left = keys[rightIndex - 1];
  const CurveKeyframe& right = keys[rightIndex];

  const double dt = right.time - left.time;
  if (dt <= 0.0) {
    return right.value;
  }
  const double u = (clampedT - left.time) / dt;
  if (left.linear && right.linear) {
    return left.value + (right.value - left.value) * u;
  }

  const double u2 = u * u;
  const double u3 = u2 * u;
  const double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
  const double h10 = u3 - 2.0 * u2 + u;
  const double h01 = -2.0 * u3 + 3.0 * u2;
  const double h11 = u3 - u2;
  return h00 * left.value + h10 * dt * left.outTangent + h01 * right.value +
         h11 * dt * right.inTangent;
}

Expected<void, ParticleError> AnimationCurve::validate() const {
  if (keys.size() > ParticleLimits::kMaxCurveKeys) {
    return Unexpected(
        ParticleError{ParticleError::Code::LimitExceeded, "Curve exceeds maximum keyframe count"});
  }
  double prevTime = -1.0;
  for (const CurveKeyframe& key : keys) {
    if (!IsFinite(key.time) || !IsFinite(key.value) || !IsFinite(key.inTangent) ||
        !IsFinite(key.outTangent)) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Non-finite value in curve keyframe"});
    }
    if (key.time < 0.0 || key.time > 1.0 || key.time < prevTime) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                      "Curve keyframe times must be non-decreasing within [0, 1]"});
    }
    prevTime = key.time;
  }
  return {};
}

MinMaxCurve MinMaxCurve::Constant(double value) {
  MinMaxCurve c;
  c.mode = Mode::Constant;
  c.constantMin = value;
  c.constantMax = value;
  return c;
}

MinMaxCurve MinMaxCurve::Between(double minValue, double maxValue) {
  MinMaxCurve c;
  c.mode = Mode::TwoConstants;
  c.constantMin = minValue;
  c.constantMax = maxValue;
  return c;
}

MinMaxCurve MinMaxCurve::FromCurve(AnimationCurve curve, double multiplier) {
  MinMaxCurve c;
  c.mode = Mode::Curve;
  c.curveMax = std::move(curve);
  c.curveMultiplier = multiplier;
  return c;
}

MinMaxCurve MinMaxCurve::BetweenCurves(AnimationCurve minCurve, AnimationCurve maxCurve,
                                       double multiplier) {
  MinMaxCurve c;
  c.mode = Mode::TwoCurves;
  c.curveMin = std::move(minCurve);
  c.curveMax = std::move(maxCurve);
  c.curveMultiplier = multiplier;
  return c;
}

double MinMaxCurve::evaluate(double normalizedTime, double lerpFactor) const {
  const double u = std::clamp(lerpFactor, 0.0, 1.0);
  switch (mode) {
    case Mode::Constant: return constantMax;
    case Mode::Curve: return curveMax.evaluate(normalizedTime) * curveMultiplier;
    case Mode::TwoConstants: return constantMin + (constantMax - constantMin) * u;
    case Mode::TwoCurves: {
      const double a = curveMin.evaluate(normalizedTime);
      const double b = curveMax.evaluate(normalizedTime);
      return (a + (b - a) * u) * curveMultiplier;
    }
  }
  return constantMax;
}

Expected<void, ParticleError> MinMaxCurve::validate() const {
  if (!IsFinite(constantMin) || !IsFinite(constantMax) || !IsFinite(curveMultiplier)) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Non-finite scalar in MinMaxCurve"});
  }
  if (mode == Mode::Curve || mode == Mode::TwoCurves) {
    if (curveMax.keys.empty()) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Curve mode requires at least one key"});
    }
    if (auto r = curveMax.validate(); !r) {
      return r;
    }
  }
  if (mode == Mode::TwoCurves) {
    if (curveMin.keys.empty()) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                      "TwoCurves mode requires at least one minCurve key"});
    }
    if (auto r = curveMin.validate(); !r) {
      return r;
    }
  }
  return {};
}

std::ostream& operator<<(std::ostream& os, MinMaxCurve::Mode mode) {
  switch (mode) {
    case MinMaxCurve::Mode::Constant: return os << "Constant";
    case MinMaxCurve::Mode::Curve: return os << "Curve";
    case MinMaxCurve::Mode::TwoConstants: return os << "TwoConstants";
    case MinMaxCurve::Mode::TwoCurves: return os << "TwoCurves";
  }
  return os << "Unknown";
}

ColorGradient ColorGradient::Solid(const ParticleColor& color) {
  ColorGradient g;
  g.colorKeys = {ColorKey{.time = 0.0, .r = color.r, .g = color.g, .b = color.b},
                 ColorKey{.time = 1.0, .r = color.r, .g = color.g, .b = color.b}};
  g.alphaKeys = {AlphaKey{.time = 0.0, .alpha = color.a}, AlphaKey{.time = 1.0, .alpha = color.a}};
  return g;
}

ColorGradient ColorGradient::Linear(const ParticleColor& startColor,
                                    const ParticleColor& endColor) {
  ColorGradient g;
  g.colorKeys = {ColorKey{.time = 0.0, .r = startColor.r, .g = startColor.g, .b = startColor.b},
                 ColorKey{.time = 1.0, .r = endColor.r, .g = endColor.g, .b = endColor.b}};
  g.alphaKeys = {AlphaKey{.time = 0.0, .alpha = startColor.a},
                 AlphaKey{.time = 1.0, .alpha = endColor.a}};
  return g;
}

ParticleColor ColorGradient::evaluate(double t) const {
  const double clampedT = std::clamp(t, 0.0, 1.0);
  ParticleColor out;

  if (!colorKeys.empty()) {
    if (clampedT <= colorKeys.front().time || colorKeys.size() == 1) {
      out.r = colorKeys.front().r;
      out.g = colorKeys.front().g;
      out.b = colorKeys.front().b;
    } else if (clampedT >= colorKeys.back().time) {
      out.r = colorKeys.back().r;
      out.g = colorKeys.back().g;
      out.b = colorKeys.back().b;
    } else {
      const auto it = std::upper_bound(
          colorKeys.begin(), colorKeys.end(), clampedT,
          [](double value, const ColorKey& key) { return value < key.time; });
      const std::size_t idx = static_cast<std::size_t>(it - colorKeys.begin());
      const ColorKey& left = colorKeys[idx - 1];
      const ColorKey& right = colorKeys[idx];
      const double dt = right.time - left.time;
      const float u = dt > 0.0 ? static_cast<float>((clampedT - left.time) / dt) : 1.0f;
      out.r = left.r + (right.r - left.r) * u;
      out.g = left.g + (right.g - left.g) * u;
      out.b = left.b + (right.b - left.b) * u;
    }
  }

  if (!alphaKeys.empty()) {
    if (clampedT <= alphaKeys.front().time || alphaKeys.size() == 1) {
      out.a = alphaKeys.front().alpha;
    } else if (clampedT >= alphaKeys.back().time) {
      out.a = alphaKeys.back().alpha;
    } else {
      const auto it = std::upper_bound(
          alphaKeys.begin(), alphaKeys.end(), clampedT,
          [](double value, const AlphaKey& key) { return value < key.time; });
      const std::size_t idx = static_cast<std::size_t>(it - alphaKeys.begin());
      const AlphaKey& left = alphaKeys[idx - 1];
      const AlphaKey& right = alphaKeys[idx];
      const double dt = right.time - left.time;
      const float u = dt > 0.0 ? static_cast<float>((clampedT - left.time) / dt) : 1.0f;
      out.a = left.alpha + (right.alpha - left.alpha) * u;
    }
  }
  return out;
}

Expected<void, ParticleError> ColorGradient::validate() const {
  if (colorKeys.size() > ParticleLimits::kMaxGradientKeys ||
      alphaKeys.size() > ParticleLimits::kMaxGradientKeys) {
    return Unexpected(
        ParticleError{ParticleError::Code::LimitExceeded, "Gradient exceeds maximum key count"});
  }
  double prevColorTime = -1.0;
  for (const ColorKey& key : colorKeys) {
    if (!IsFinite(key.time) || key.time < 0.0 || key.time > 1.0 || key.time < prevColorTime ||
        !std::isfinite(key.r) || !std::isfinite(key.g) || !std::isfinite(key.b)) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Invalid color key in gradient"});
    }
    prevColorTime = key.time;
  }
  double prevAlphaTime = -1.0;
  for (const AlphaKey& key : alphaKeys) {
    if (!IsFinite(key.time) || key.time < 0.0 || key.time > 1.0 || key.time < prevAlphaTime ||
        !std::isfinite(key.alpha)) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Invalid alpha key in gradient"});
    }
    prevAlphaTime = key.time;
  }
  return {};
}

MinMaxGradient MinMaxGradient::Solid(const ParticleColor& color) {
  MinMaxGradient g;
  g.mode = Mode::Color;
  g.colorMin = color;
  g.colorMax = color;
  return g;
}

MinMaxGradient MinMaxGradient::Between(const ParticleColor& minColor,
                                       const ParticleColor& maxColor) {
  MinMaxGradient g;
  g.mode = Mode::TwoColors;
  g.colorMin = minColor;
  g.colorMax = maxColor;
  return g;
}

MinMaxGradient MinMaxGradient::FromGradient(ColorGradient gradient) {
  MinMaxGradient g;
  g.mode = Mode::Gradient;
  g.gradientMax = std::move(gradient);
  return g;
}

MinMaxGradient MinMaxGradient::BetweenGradients(ColorGradient minGradient,
                                                ColorGradient maxGradient) {
  MinMaxGradient g;
  g.mode = Mode::TwoGradients;
  g.gradientMin = std::move(minGradient);
  g.gradientMax = std::move(maxGradient);
  return g;
}

ParticleColor MinMaxGradient::evaluate(double normalizedTime, double lerpFactor) const {
  switch (mode) {
    case Mode::Color: return colorMax;
    case Mode::Gradient: return gradientMax.evaluate(normalizedTime);
    case Mode::TwoColors: return ParticleColor::Lerp(colorMin, colorMax, lerpFactor);
    case Mode::TwoGradients:
      return ParticleColor::Lerp(gradientMin.evaluate(normalizedTime),
                                 gradientMax.evaluate(normalizedTime), lerpFactor);
  }
  return colorMax;
}

Expected<void, ParticleError> MinMaxGradient::validate() const {
  if (!IsFiniteColor(colorMin) || !IsFiniteColor(colorMax)) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Non-finite color in MinMaxGradient"});
  }
  if (mode == Mode::Gradient || mode == Mode::TwoGradients) {
    if (auto r = gradientMax.validate(); !r) {
      return r;
    }
  }
  if (mode == Mode::TwoGradients) {
    if (auto r = gradientMin.validate(); !r) {
      return r;
    }
  }
  return {};
}

std::ostream& operator<<(std::ostream& os, MinMaxGradient::Mode mode) {
  switch (mode) {
    case MinMaxGradient::Mode::Color: return os << "Color";
    case MinMaxGradient::Mode::Gradient: return os << "Gradient";
    case MinMaxGradient::Mode::TwoColors: return os << "TwoColors";
    case MinMaxGradient::Mode::TwoGradients: return os << "TwoGradients";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, SimulationSpace space) {
  switch (space) {
    case SimulationSpace::World: return os << "World";
    case SimulationSpace::Local: return os << "Local";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, ScalingMode mode) {
  switch (mode) {
    case ScalingMode::Hierarchy: return os << "Hierarchy";
    case ScalingMode::Local: return os << "Local";
    case ScalingMode::Shape: return os << "Shape";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, ShapeType type) {
  switch (type) {
    case ShapeType::Point: return os << "Point";
    case ShapeType::Circle: return os << "Circle";
    case ShapeType::CircleEdge: return os << "CircleEdge";
    case ShapeType::Cone: return os << "Cone";
    case ShapeType::Edge: return os << "Edge";
    case ShapeType::Box: return os << "Box";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, BlendMode mode) {
  switch (mode) {
    case BlendMode::Normal: return os << "Normal";
    case BlendMode::Additive: return os << "Additive";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, RenderMode mode) {
  switch (mode) {
    case RenderMode::Billboard: return os << "Billboard";
    case RenderMode::StretchedBillboard: return os << "StretchedBillboard";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, SortMode mode) {
  switch (mode) {
    case SortMode::None: return os << "None";
    case SortMode::OldestFirst: return os << "OldestFirst";
    case SortMode::YoungestFirst: return os << "YoungestFirst";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, SubEmitterTrigger trigger) {
  switch (trigger) {
    case SubEmitterTrigger::Birth: return os << "Birth";
    case SubEmitterTrigger::Death: return os << "Death";
    case SubEmitterTrigger::Manual: return os << "Manual";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, BuiltinShapeKind kind) {
  switch (kind) {
    case BuiltinShapeKind::Circle: return os << "Circle";
    case BuiltinShapeKind::Square: return os << "Square";
    case BuiltinShapeKind::Diamond: return os << "Diamond";
    case BuiltinShapeKind::Star: return os << "Star";
  }
  return os << "Unknown";
}

std::ostream& operator<<(std::ostream& os, VisualKind kind) {
  switch (kind) {
    case VisualKind::BuiltinShape: return os << "BuiltinShape";
    case VisualKind::SvgElementRef: return os << "SvgElementRef";
    case VisualKind::SvgPath: return os << "SvgPath";
    case VisualKind::Sprite: return os << "Sprite";
  }
  return os << "Unknown";
}

Expected<void, ParticleError> EmitterDescription::validate() const {
  if (!IsFinite(duration) || duration <= 0.0) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "Emitter duration must be positive"});
  }
  if (!IsFinite(simulationSpeed) || simulationSpeed < 0.0) {
    return Unexpected(
        ParticleError{ParticleError::Code::InvalidValue, "simulationSpeed must be non-negative"});
  }
  if (maxParticles > ParticleLimits::kMaxParticlesPerEmitter) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "maxParticles exceeds ParticleLimits::kMaxParticlesPerEmitter"});
  }
  if (!IsFinite(gravity.x) || !IsFinite(gravity.y) || !IsFinite(velocityScale) ||
      !IsFinite(lengthScale) || !IsFinite(visual.baseRadius) || visual.baseRadius <= 0.0) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Non-finite or invalid emitter physics/visual setting"});
  }
  if (auto r = startDelay.validate(); !r) {
    return r;
  }
  if (auto r = startLifetime.validate(); !r) {
    return r;
  }
  if (auto r = startSpeed.validate(); !r) {
    return r;
  }
  if (auto r = startSize.validate(); !r) {
    return r;
  }
  if (auto r = startRotation.validate(); !r) {
    return r;
  }
  if (auto r = startColor.validate(); !r) {
    return r;
  }
  if (auto r = gravityModifier.validate(); !r) {
    return r;
  }
  if (auto r = ValidateEmissionModule(emission); !r) {
    return r;
  }
  if (auto r = ValidateShapeModule(shape); !r) {
    return r;
  }
  if (auto r = ValidateOverLifetimeModules(*this); !r) {
    return r;
  }
  if (auto r = ValidateExtraModules(*this); !r) {
    return r;
  }
  return {};
}

ParticleEffectDescription ParticleEffectDescription::FromEmitter(EmitterDescription emitter) {
  ParticleEffectDescription effect;
  effect.emitters.push_back(std::move(emitter));
  return effect;
}

Expected<void, ParticleError> ParticleEffectDescription::validate() const {
  if (emitters.empty()) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Particle effect must contain at least one emitter"});
  }
  if (emitters.size() + subEmitters.size() > ParticleLimits::kMaxEmittersPerEffect) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "Effect exceeds maximum emitter count"});
  }
  std::uint64_t totalBudget = 0;
  for (const EmitterDescription& emitter : emitters) {
    if (auto r = emitter.validate(); !r) {
      return r;
    }
    totalBudget += emitter.maxParticles;
  }
  for (const EmitterDescription& sub : subEmitters) {
    if (auto r = sub.validate(); !r) {
      return r;
    }
    totalBudget += sub.maxParticles;
  }
  if (totalBudget > ParticleLimits::kMaxTotalParticles) {
    return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                    "Sum of emitter maxParticles exceeds total particle cap"});
  }

  auto validateSubRefs = [&](const EmitterDescription& owner) -> Expected<void, ParticleError> {
    for (const SubEmitterEntry& ref : owner.subEmitters) {
      if (ref.emitterIndex.has_value()) {
        if (*ref.emitterIndex >= subEmitters.size()) {
          return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                          "Sub-emitter index out of range"});
        }
      } else if (!ref.emitterName.empty()) {
        const bool found = std::any_of(subEmitters.begin(), subEmitters.end(),
                                       [&](const EmitterDescription& candidate) {
                                         return candidate.name == ref.emitterName;
                                       });
        if (!found) {
          return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                          "Sub-emitter name not found: " + ref.emitterName});
        }
      } else {
        return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                        "Sub-emitter must specify emitterName or emitterIndex"});
      }
    }
    return {};
  };

  for (const EmitterDescription& emitter : emitters) {
    if (auto r = validateSubRefs(emitter); !r) {
      return r;
    }
  }
  for (const EmitterDescription& sub : subEmitters) {
    if (auto r = validateSubRefs(sub); !r) {
      return r;
    }
  }
  return {};
}

}  // namespace donner::engine
