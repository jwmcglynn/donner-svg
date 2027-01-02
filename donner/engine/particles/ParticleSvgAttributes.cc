#include "donner/engine/particles/ParticleSvgAttributes.h"

#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "donner/base/xml/XMLQualifiedName.h"

namespace donner::engine {

namespace {

std::string_view Trim(std::string_view s) {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

Expected<double, ParticleError> ParseDouble(std::string_view text, std::string_view field) {
  const std::string_view trimmed = Trim(text);
  if (trimmed.empty()) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                    "Empty number for " + std::string(field)});
  }
  std::string copy(trimmed);
  char* endPtr = nullptr;
  const double value = std::strtod(copy.c_str(), &endPtr);
  if (endPtr != copy.c_str() + copy.size() || !std::isfinite(value)) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Invalid number for " + std::string(field)});
  }
  return value;
}

Expected<bool, ParticleError> ParseBool(std::string_view text, std::string_view field) {
  const std::string_view t = Trim(text);
  if (t == "true" || t == "1") {
    return true;
  }
  if (t == "false" || t == "0") {
    return false;
  }
  return Unexpected(
      ParticleError{ParticleError::Code::InvalidValue, "Invalid bool for " + std::string(field)});
}

Expected<std::uint32_t, ParticleError> ParseUint32(std::string_view text, std::string_view field) {
  Expected<double, ParticleError> n = ParseDouble(text, field);
  if (!n) {
    return Unexpected(n.error());
  }
  if (*n < 0.0 || *n > static_cast<double>(std::numeric_limits<std::uint32_t>::max()) ||
      std::floor(*n) != *n) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                    "Invalid integer for " + std::string(field)});
  }
  return static_cast<std::uint32_t>(*n);
}

Expected<std::uint64_t, ParticleError> ParseUint64(std::string_view text, std::string_view field) {
  const std::string_view t = Trim(text);
  if (t.empty()) {
    return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                    "Empty integer for " + std::string(field)});
  }
  std::uint64_t value = 0;
  for (char ch : t) {
    if (ch < '0' || ch > '9') {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                      "Invalid unsigned integer for " + std::string(field)});
    }
    const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10u) {
      return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                      "Integer overflow for " + std::string(field)});
    }
    value = value * 10u + digit;
  }
  return value;
}

std::vector<std::string_view> Split(std::string_view text, char delimiter) {
  std::vector<std::string_view> parts;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t pos = text.find(delimiter, start);
    if (pos == std::string_view::npos) {
      parts.push_back(Trim(text.substr(start)));
      break;
    }
    parts.push_back(Trim(text.substr(start, pos - start)));
    start = pos + 1;
  }
  return parts;
}

/// Parse curve shorthand: `"5"`, `"1..5"`, or `"0:1,0.5:0.8,1:0"`.
Expected<MinMaxCurve, ParticleError> ParseCurveAttr(std::string_view text, std::string_view field) {
  const std::string_view t = Trim(text);
  if (t.find(':') != std::string_view::npos) {
    const std::vector<std::string_view> pairs = Split(t, ',');
    if (pairs.size() > ParticleLimits::kMaxCurveKeys) {
      return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                      "Too many curve stops in " + std::string(field)});
    }
    AnimationCurve curve;
    for (std::string_view pair : pairs) {
      const std::size_t colon = pair.find(':');
      if (colon == std::string_view::npos) {
        return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                        "Expected time:value in " + std::string(field)});
      }
      auto timeVal = ParseDouble(pair.substr(0, colon), field);
      auto valueVal = ParseDouble(pair.substr(colon + 1), field);
      if (!timeVal || !valueVal) {
        return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                        "Invalid curve stop in " + std::string(field)});
      }
      curve.keys.push_back(CurveKeyframe{.time = *timeVal, .value = *valueVal, .linear = true});
    }
    if (auto r = curve.validate(); !r) {
      return Unexpected(r.error());
    }
    return MinMaxCurve::FromCurve(std::move(curve));
  }
  if (const std::size_t rangePos = t.find(".."); rangePos != std::string_view::npos) {
    auto lo = ParseDouble(t.substr(0, rangePos), field);
    auto hi = ParseDouble(t.substr(rangePos + 2), field);
    if (!lo || !hi) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue,
                                      "Invalid range in " + std::string(field)});
    }
    return MinMaxCurve::Between(*lo, *hi);
  }
  auto val = ParseDouble(t, field);
  if (!val) {
    return Unexpected(val.error());
  }
  return MinMaxCurve::Constant(*val);
}

/// Parse gradient shorthand: `"#ff0000"`, `"#ff0000..#0000ff"`, or `"#ffffff@0,#ff000000@1"`.
Expected<MinMaxGradient, ParticleError> ParseGradientAttr(std::string_view text,
                                                          std::string_view field) {
  const std::string_view t = Trim(text);
  if (t.find('@') != std::string_view::npos) {
    const std::vector<std::string_view> stops = Split(t, ',');
    if (stops.size() > ParticleLimits::kMaxGradientKeys) {
      return Unexpected(ParticleError{ParticleError::Code::LimitExceeded,
                                      "Too many gradient stops in " + std::string(field)});
    }
    ColorGradient grad;
    for (std::string_view stop : stops) {
      const std::size_t atPos = stop.find('@');
      if (atPos == std::string_view::npos) {
        return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                        "Expected #color@time in " + std::string(field)});
      }
      auto col = ParticleColor::FromHex(Trim(stop.substr(0, atPos)));
      auto timeVal = ParseDouble(stop.substr(atPos + 1), field);
      if (!col) {
        return Unexpected(col.error());
      }
      if (!timeVal) {
        return Unexpected(timeVal.error());
      }
      grad.colorKeys.push_back(ColorKey{*timeVal, col->r, col->g, col->b});
      grad.alphaKeys.push_back(AlphaKey{*timeVal, col->a});
    }
    if (auto r = grad.validate(); !r) {
      return Unexpected(r.error());
    }
    return MinMaxGradient::FromGradient(std::move(grad));
  }
  if (const std::size_t rangePos = t.find(".."); rangePos != std::string_view::npos) {
    auto cMin = ParticleColor::FromHex(Trim(t.substr(0, rangePos)));
    auto cMax = ParticleColor::FromHex(Trim(t.substr(rangePos + 2)));
    if (!cMin) {
      return Unexpected(cMin.error());
    }
    if (!cMax) {
      return Unexpected(cMax.error());
    }
    return MinMaxGradient::Between(*cMin, *cMax);
  }
  auto col = ParticleColor::FromHex(t);
  if (!col) {
    return Unexpected(col.error());
  }
  return MinMaxGradient::Solid(*col);
}

/// Parse burst list shorthand: `"0:15;1.0:10..20"`.
Expected<std::vector<Burst>, ParticleError> ParseBurstsAttr(std::string_view text) {
  std::vector<Burst> bursts;
  const std::string_view trimmed = Trim(text);
  if (trimmed.empty()) {
    return bursts;
  }
  const std::vector<std::string_view> entries = Split(trimmed, ';');
  if (entries.size() > ParticleLimits::kMaxBurstsPerEmitter) {
    return Unexpected(
        ParticleError{ParticleError::Code::LimitExceeded, "Too many bursts in attribute"});
  }
  for (std::string_view entry : entries) {
    if (entry.empty()) {
      continue;
    }
    const std::size_t colon = entry.find(':');
    if (colon == std::string_view::npos) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                      "Burst entry must be time:count or time:min..max"});
    }
    auto timeVal = ParseDouble(entry.substr(0, colon), "burst.time");
    if (!timeVal) {
      return Unexpected(timeVal.error());
    }
    const std::string_view countPart = Trim(entry.substr(colon + 1));
    Burst burst;
    burst.time = *timeVal;
    if (const std::size_t rangePos = countPart.find(".."); rangePos != std::string_view::npos) {
      auto minC = ParseUint32(countPart.substr(0, rangePos), "burst.minCount");
      auto maxC = ParseUint32(countPart.substr(rangePos + 2), "burst.maxCount");
      if (!minC || !maxC) {
        return Unexpected(
            ParticleError{ParticleError::Code::InvalidValue, "Invalid burst count range"});
      }
      burst.minCount = *minC;
      burst.maxCount = *maxC;
    } else {
      auto cnt = ParseUint32(countPart, "burst.count");
      if (!cnt) {
        return Unexpected(cnt.error());
      }
      burst.minCount = *cnt;
      burst.maxCount = *cnt;
    }
    bursts.push_back(burst);
  }
  return bursts;
}

std::optional<RcString> GetNamespacedAttr(const svg::SVGElement& element, std::string_view prefix,
                                          std::string_view localName) {
  return element.getAttribute(xml::XMLQualifiedNameRef(prefix, localName));
}

bool HasAnyNamespacedAttr(const svg::SVGElement& element, std::string_view prefix) {
  const auto attrs = element.attributes();
  for (const xml::XMLQualifiedNameRef& attr : attrs) {
    if (attr.namespacePrefix == prefix) {
      return true;
    }
  }
  return false;
}

Expected<void, ParticleError> ParseShapeAttrs(const svg::SVGElement& element,
                                              std::string_view prefix, ShapeModule& shape) {
  if (auto v = GetNamespacedAttr(element, prefix, "shape")) {
    const std::string_view s = Trim(*v);
    if (s == "point") {
      shape.type = ShapeType::Point;
    } else if (s == "circle") {
      shape.type = ShapeType::Circle;
    } else if (s == "circleEdge" || s == "circle-edge" || s == "ring") {
      shape.type = ShapeType::CircleEdge;
    } else if (s == "cone") {
      shape.type = ShapeType::Cone;
    } else if (s == "edge") {
      shape.type = ShapeType::Edge;
    } else if (s == "box") {
      shape.type = ShapeType::Box;
    } else {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Unknown shape: " + std::string(s)});
    }
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-radius")) {
    auto n = ParseDouble(*v, "shape-radius");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.radius = *n;
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-angle")) {
    auto n = ParseDouble(*v, "shape-angle");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.angleDegrees = *n;
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-arc")) {
    auto n = ParseDouble(*v, "shape-arc");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.arcDegrees = *n;
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-length")) {
    auto n = ParseDouble(*v, "shape-length");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.length = *n;
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-box")) {
    const auto parts = Split(*v, ',');
    if (parts.size() != 2) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidSyntax, "shape-box must be 'width,height'"});
    }
    auto w = ParseDouble(parts[0], "shape-box.x");
    auto h = ParseDouble(parts[1], "shape-box.y");
    if (!w || !h) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue, "Invalid shape-box"});
    }
    shape.boxSize = Vector2d(*w, *h);
  }
  if (auto v = GetNamespacedAttr(element, prefix, "shape-random-direction")) {
    auto n = ParseDouble(*v, "shape-random-direction");
    if (!n) {
      return Unexpected(n.error());
    }
    shape.randomDirectionAmount = *n;
  }
  return {};
}

Expected<void, ParticleError> ParseModuleAttrs(const svg::SVGElement& element,
                                               std::string_view prefix, EmitterDescription& out) {
  if (auto v = GetNamespacedAttr(element, prefix, "size-over-lifetime")) {
    auto c = ParseCurveAttr(*v, "size-over-lifetime");
    if (!c) {
      return Unexpected(c.error());
    }
    out.sizeOverLifetime.enabled = true;
    out.sizeOverLifetime.curve = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, prefix, "color-over-lifetime")) {
    auto g = ParseGradientAttr(*v, "color-over-lifetime");
    if (!g) {
      return Unexpected(g.error());
    }
    out.colorOverLifetime.enabled = true;
    out.colorOverLifetime.gradient = std::move(*g);
  }
  if (auto v = GetNamespacedAttr(element, prefix, "rotation-over-lifetime")) {
    auto c = ParseCurveAttr(*v, "rotation-over-lifetime");
    if (!c) {
      return Unexpected(c.error());
    }
    out.rotationOverLifetime.enabled = true;
    out.rotationOverLifetime.angularVelocity = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, prefix, "velocity-over-lifetime")) {
    const auto parts = Split(*v, ',');
    if (parts.size() != 2) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                      "velocity-over-lifetime must be 'vx,vy'"});
    }
    auto vx = ParseCurveAttr(parts[0], "velocity-over-lifetime.x");
    auto vy = ParseCurveAttr(parts[1], "velocity-over-lifetime.y");
    if (!vx || !vy) {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Invalid velocity-over-lifetime"});
    }
    out.velocityOverLifetime.enabled = true;
    out.velocityOverLifetime.x = std::move(*vx);
    out.velocityOverLifetime.y = std::move(*vy);
  }
  if (auto v = GetNamespacedAttr(element, prefix, "limit-velocity")) {
    const auto parts = Split(*v, ',');
    if (parts.empty() || parts.size() > 2) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                      "limit-velocity must be 'limit' or 'limit,dampen'"});
    }
    auto lim = ParseCurveAttr(parts[0], "limit-velocity.limit");
    if (!lim) {
      return Unexpected(lim.error());
    }
    out.limitVelocityOverLifetime.enabled = true;
    out.limitVelocityOverLifetime.limit = std::move(*lim);
    if (parts.size() == 2) {
      auto damp = ParseDouble(parts[1], "limit-velocity.dampen");
      if (!damp) {
        return Unexpected(damp.error());
      }
      out.limitVelocityOverLifetime.dampen = *damp;
    }
  }
  if (auto v = GetNamespacedAttr(element, prefix, "noise")) {
    const auto parts = Split(*v, ',');
    if (parts.empty() || parts.size() > 3) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                      "noise must be 'strength[,frequency[,scrollSpeed]]'"});
    }
    auto str = ParseCurveAttr(parts[0], "noise.strength");
    if (!str) {
      return Unexpected(str.error());
    }
    out.noise.enabled = true;
    out.noise.strength = std::move(*str);
    if (parts.size() >= 2) {
      auto freq = ParseDouble(parts[1], "noise.frequency");
      if (!freq) {
        return Unexpected(freq.error());
      }
      out.noise.frequency = *freq;
    }
    if (parts.size() >= 3) {
      auto scroll = ParseDouble(parts[2], "noise.scrollSpeed");
      if (!scroll) {
        return Unexpected(scroll.error());
      }
      out.noise.scrollSpeed = *scroll;
    }
  }
  if (auto v = GetNamespacedAttr(element, prefix, "texture-sheet")) {
    const auto parts = Split(*v, 'x');
    if (parts.size() != 2) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidSyntax,
                                      "texture-sheet must be 'tilesXxtilesY'"});
    }
    auto tx = ParseUint32(parts[0], "texture-sheet.tilesX");
    auto ty = ParseUint32(parts[1], "texture-sheet.tilesY");
    if (!tx || !ty) {
      return Unexpected(ParticleError{ParticleError::Code::InvalidValue, "Invalid texture-sheet"});
    }
    out.textureSheet.enabled = true;
    out.textureSheet.tilesX = *tx;
    out.textureSheet.tilesY = *ty;
  }
  if (auto v = GetNamespacedAttr(element, prefix, "trails")) {
    auto en = ParseBool(*v, "trails");
    if (!en.has_value()) {
      return Unexpected(en.error());
    }
    out.trails.enabled = *en;
  }
  return {};
}

Expected<void, ParticleError> CollectEmittersRecursive(const svg::SVGElement& element,
                                                       std::string_view prefix,
                                                       ParticleEffectDescription& effect) {
  if (HasAnyNamespacedAttr(element, prefix)) {
    if (effect.emitters.size() + effect.subEmitters.size() >=
        ParticleLimits::kMaxEmittersPerEffect) {
      return Unexpected(
          ParticleError{ParticleError::Code::LimitExceeded, "SVG exceeds maximum emitter count"});
    }
    Expected<EmitterDescription, ParticleError> emitter =
        ParseEmitterFromSvgElement(element, prefix);
    if (!emitter) {
      return Unexpected(emitter.error());
    }
    bool isSubEmitter = false;
    if (auto subFlag = GetNamespacedAttr(element, prefix, "sub-emitter")) {
      auto b = ParseBool(*subFlag, "sub-emitter");
      if (!b.has_value()) {
        return Unexpected(b.error());
      }
      isSubEmitter = *b;
    }
    if (isSubEmitter) {
      effect.subEmitters.push_back(std::move(*emitter));
    } else {
      effect.emitters.push_back(std::move(*emitter));
    }
  }

  for (std::optional<svg::SVGElement> child = element.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (auto r = CollectEmittersRecursive(*child, prefix, effect); !r) {
      return r;
    }
  }
  return {};
}

}  // namespace

Expected<EmitterDescription, ParticleError> ParseEmitterFromSvgElement(
    const svg::SVGElement& element, std::string_view namespacePrefix) {
  EmitterDescription out;
  const RcString id = element.id();
  if (!id.empty()) {
    out.name = std::string(static_cast<std::string_view>(id));
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "name")) {
    out.name = std::string(static_cast<std::string_view>(*v));
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "duration")) {
    auto n = ParseDouble(*v, "duration");
    if (!n) {
      return Unexpected(n.error());
    }
    out.duration = *n;
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "loop")) {
    auto b = ParseBool(*v, "loop");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    out.loop = *b;
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "prewarm")) {
    auto b = ParseBool(*v, "prewarm");
    if (!b.has_value()) {
      return Unexpected(b.error());
    }
    out.prewarm = *b;
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "delay")) {
    auto c = ParseCurveAttr(*v, "delay");
    if (!c) {
      return Unexpected(c.error());
    }
    out.startDelay = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "rate")) {
    auto c = ParseCurveAttr(*v, "rate");
    if (!c) {
      return Unexpected(c.error());
    }
    out.emission.rateOverTime = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "rate-over-distance")) {
    auto c = ParseCurveAttr(*v, "rate-over-distance");
    if (!c) {
      return Unexpected(c.error());
    }
    out.emission.rateOverDistance = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "bursts")) {
    auto bs = ParseBurstsAttr(*v);
    if (!bs) {
      return Unexpected(bs.error());
    }
    out.emission.bursts = std::move(*bs);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "start-lifetime")) {
    auto c = ParseCurveAttr(*v, "start-lifetime");
    if (!c) {
      return Unexpected(c.error());
    }
    out.startLifetime = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "start-speed")) {
    auto c = ParseCurveAttr(*v, "start-speed");
    if (!c) {
      return Unexpected(c.error());
    }
    out.startSpeed = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "start-size")) {
    auto c = ParseCurveAttr(*v, "start-size");
    if (!c) {
      return Unexpected(c.error());
    }
    out.startSize = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "start-rotation")) {
    auto c = ParseCurveAttr(*v, "start-rotation");
    if (!c) {
      return Unexpected(c.error());
    }
    out.startRotation = std::move(*c);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "start-color")) {
    auto g = ParseGradientAttr(*v, "start-color");
    if (!g) {
      return Unexpected(g.error());
    }
    out.startColor = std::move(*g);
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "gravity")) {
    const auto parts = Split(*v, ',');
    if (parts.size() == 1) {
      auto gy = ParseDouble(parts[0], "gravity");
      if (!gy) {
        return Unexpected(gy.error());
      }
      out.gravity = Vector2d(0.0, *gy);
    } else if (parts.size() == 2) {
      auto gx = ParseDouble(parts[0], "gravity.x");
      auto gy = ParseDouble(parts[1], "gravity.y");
      if (!gx || !gy) {
        return Unexpected(ParticleError{ParticleError::Code::InvalidValue, "Invalid gravity"});
      }
      out.gravity = Vector2d(*gx, *gy);
    } else {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidSyntax, "gravity must be 'y' or 'x,y'"});
    }
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "space")) {
    const std::string_view s = Trim(*v);
    if (s == "local") {
      out.space = SimulationSpace::Local;
    } else if (s == "world") {
      out.space = SimulationSpace::World;
    } else {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Unknown space: " + std::string(s)});
    }
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "max-particles")) {
    auto n = ParseUint32(*v, "max-particles");
    if (!n) {
      return Unexpected(n.error());
    }
    out.maxParticles = *n;
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "seed")) {
    auto n = ParseUint64(*v, "seed");
    if (!n) {
      return Unexpected(n.error());
    }
    out.seed = *n;
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "blend")) {
    const std::string_view s = Trim(*v);
    if (s == "additive") {
      out.blendMode = BlendMode::Additive;
    } else if (s == "normal" || s == "alpha") {
      out.blendMode = BlendMode::Normal;
    } else {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Unknown blend: " + std::string(s)});
    }
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "visual")) {
    const std::string_view s = Trim(*v);
    if (!s.empty() && s.front() == '#') {
      out.visual.kind = VisualKind::SvgElementRef;
      out.visual.svgHref = std::string(s);
    } else if (s == "circle") {
      out.visual.kind = VisualKind::BuiltinShape;
      out.visual.builtinShape = BuiltinShapeKind::Circle;
    } else if (s == "square" || s == "rect") {
      out.visual.kind = VisualKind::BuiltinShape;
      out.visual.builtinShape = BuiltinShapeKind::Square;
    } else if (s == "diamond") {
      out.visual.kind = VisualKind::BuiltinShape;
      out.visual.builtinShape = BuiltinShapeKind::Diamond;
    } else if (s == "star") {
      out.visual.kind = VisualKind::BuiltinShape;
      out.visual.builtinShape = BuiltinShapeKind::Star;
    } else {
      return Unexpected(
          ParticleError{ParticleError::Code::InvalidValue, "Unknown visual: " + std::string(s)});
    }
  }
  if (auto v = GetNamespacedAttr(element, namespacePrefix, "visual-radius")) {
    auto n = ParseDouble(*v, "visual-radius");
    if (!n) {
      return Unexpected(n.error());
    }
    out.visual.baseRadius = *n;
  }

  if (auto r = ParseShapeAttrs(element, namespacePrefix, out.shape); !r) {
    return Unexpected(r.error());
  }
  if (auto r = ParseModuleAttrs(element, namespacePrefix, out); !r) {
    return Unexpected(r.error());
  }
  if (auto r = out.validate(); !r) {
    return Unexpected(r.error());
  }
  return out;
}

Expected<ParticleEffectDescription, ParticleError> ParseEffectFromSvgDocument(
    const svg::SVGDocument& document, std::string_view namespacePrefix) {
  ParticleEffectDescription effect;
  const svg::SVGElement root = document.svgElement();
  if (auto r = CollectEmittersRecursive(root, namespacePrefix, effect); !r) {
    return Unexpected(r.error());
  }
  if (auto r = effect.validate(); !r) {
    return Unexpected(r.error());
  }
  return effect;
}

}  // namespace donner::engine
