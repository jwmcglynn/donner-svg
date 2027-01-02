#include "donner/engine/anim/Clip.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "donner/base/MathUtils.h"

namespace donner::engine {
namespace {

double WrapAngleRadians(double angle) {
  constexpr double kTwoPi = 2.0 * MathConstants<double>::kPi;
  return std::remainder(angle, kTwoPi);
}

double LerpAngleRadians(double a, double b, double weight) {
  return a + WrapAngleRadians(b - a) * weight;
}

bool TargetAllowed(std::string_view key, const std::set<std::string, std::less<>>* allowedTargets) {
  if (allowedTargets == nullptr) {
    return true;
  }
  const std::string_view target = TargetFromChannelKey(key);
  return allowedTargets->find(target) != allowedTargets->end() ||
         allowedTargets->find(key) != allowedTargets->end();
}

template <typename KeyT>
const KeyT* SampleStepKey(const std::vector<KeyT>& keys, double time) {
  if (keys.empty()) {
    return nullptr;
  }
  if (time < keys.front().time) {
    return &keys.front();
  }
  auto upper = std::upper_bound(keys.begin(), keys.end(), time,
                                [](double t, const KeyT& key) { return t < key.time; });
  if (upper == keys.begin()) {
    return &keys.front();
  }
  return &(*(upper - 1));
}

void BlendScalarChannel(std::uint8_t baseMask, std::uint8_t overlayMask, std::uint8_t bit,
                        double defaultVal, double overlayVal, double weight, double& outVal) {
  if ((overlayMask & bit) == 0u) {
    return;
  }
  const double baseVal = (baseMask & bit) != 0u ? outVal : defaultVal;
  outVal = baseVal + (overlayVal - baseVal) * weight;
}

Transform2DValue BlendPartialTransforms(const Transform2DValue& base,
                                        const Transform2DValue& overlay, double weight) {
  Transform2DValue out = base;
  out.authoredChannels =
      static_cast<std::uint8_t>(base.authoredChannels | overlay.authoredChannels);
  BlendScalarChannel(base.authoredChannels, overlay.authoredChannels, Transform2DValue::kPosX, 0.0,
                     overlay.position.x, weight, out.position.x);
  BlendScalarChannel(base.authoredChannels, overlay.authoredChannels, Transform2DValue::kPosY, 0.0,
                     overlay.position.y, weight, out.position.y);
  if ((overlay.authoredChannels & Transform2DValue::kRotation) != 0u) {
    const double baseVal =
        (base.authoredChannels & Transform2DValue::kRotation) != 0u ? base.rotationRadians : 0.0;
    out.rotationRadians = LerpAngleRadians(baseVal, overlay.rotationRadians, weight);
  }
  BlendScalarChannel(base.authoredChannels, overlay.authoredChannels, Transform2DValue::kScaleX,
                     1.0, overlay.scale.x, weight, out.scale.x);
  BlendScalarChannel(base.authoredChannels, overlay.authoredChannels, Transform2DValue::kScaleY,
                     1.0, overlay.scale.y, weight, out.scale.y);
  return out;
}

void BlendTransformMap(const ClipSample& overlay, double weight,
                       const std::set<std::string, std::less<>>* allowedTargets, ClipSample& out) {
  for (const auto& [target, value] : overlay.transforms) {
    if (!TargetAllowed(target, allowedTargets)) {
      continue;
    }
    const auto it = out.transforms.find(target);
    if (it == out.transforms.end()) {
      Transform2DValue identity;
      identity.authoredChannels = Transform2DValue::kNone;
      out.transforms.emplace(target, BlendPartialTransforms(identity, value, weight));
    } else {
      it->second = BlendPartialTransforms(it->second, value, weight);
    }
  }
}

void BlendScalarMaps(const ClipSample& overlay, double weight,
                     const std::set<std::string, std::less<>>* allowedTargets, ClipSample& out) {
  for (const auto& [target, value] : overlay.opacities) {
    if (!TargetAllowed(target, allowedTargets)) {
      continue;
    }
    const auto it = out.opacities.find(target);
    const double baseVal = it == out.opacities.end() ? 1.0 : it->second;
    out.opacities[target] = baseVal + (value - baseVal) * weight;
  }
  for (const auto& [key, value] : overlay.colors) {
    if (!TargetAllowed(key, allowedTargets)) {
      continue;
    }
    const auto it = out.colors.find(key);
    const ColorValue baseVal = it == out.colors.end() ? value : it->second;
    out.colors[key] = ColorValue::Blend(baseVal, value, weight);
  }
  for (const auto& [key, value] : overlay.numbers) {
    if (!TargetAllowed(key, allowedTargets)) {
      continue;
    }
    const auto it = out.numbers.find(key);
    const double baseVal = it == out.numbers.end() ? 0.0 : it->second;
    out.numbers[key] = baseVal + (value - baseVal) * weight;
  }
}

void BlendDiscreteMaps(const ClipSample& overlay,
                       const std::set<std::string, std::less<>>* allowedTargets, ClipSample& out) {
  for (const auto& [target, visible] : overlay.visibilities) {
    if (TargetAllowed(target, allowedTargets)) {
      out.visibilities[target] = visible;
    }
  }
  for (const auto& [target, sprite] : overlay.sprites) {
    if (TargetAllowed(target, allowedTargets)) {
      out.sprites[target] = sprite;
    }
  }
  if (!overlay.drawOrder.empty() && allowedTargets == nullptr) {
    out.drawOrder = overlay.drawOrder;
  }
}

void SampleTransformTracks(const std::vector<TransformTrack>& tracks, double sampleTime,
                           ClipSample& out) {
  for (const TransformTrack& track : tracks) {
    Transform2DValue value;
    value.authoredChannels = Transform2DValue::kNone;
    if (!track.posX.empty()) {
      value.position.x = track.posX.evaluate(sampleTime);
      value.authoredChannels |= Transform2DValue::kPosX;
    }
    if (!track.posY.empty()) {
      value.position.y = track.posY.evaluate(sampleTime);
      value.authoredChannels |= Transform2DValue::kPosY;
    }
    if (!track.rotation.empty()) {
      value.rotationRadians = track.rotation.evaluate(sampleTime);
      value.authoredChannels |= Transform2DValue::kRotation;
    }
    if (!track.scaleX.empty()) {
      value.scale.x = track.scaleX.evaluate(sampleTime);
      value.authoredChannels |= Transform2DValue::kScaleX;
    }
    if (!track.scaleY.empty()) {
      value.scale.y = track.scaleY.evaluate(sampleTime);
      value.authoredChannels |= Transform2DValue::kScaleY;
    }
    if (value.authoredChannels != Transform2DValue::kNone) {
      out.transforms[track.target] = value;
    }
  }
}

double SampleColorChannel(const Curve& curve, double sampleTime, double fallback) {
  return curve.empty() ? fallback : std::clamp(curve.evaluate(sampleTime), 0.0, 1.0);
}

void SampleScalarAndColorTracks(const Clip& clip, double sampleTime, ClipSample& out) {
  for (const FloatTrack& track : clip.opacityTracks) {
    if (!track.curve.empty()) {
      out.opacities[track.target] = std::clamp(track.curve.evaluate(sampleTime), 0.0, 1.0);
    }
  }
  for (const ColorTrack& track : clip.colorTracks) {
    if (track.r.empty() && track.g.empty() && track.b.empty() && track.a.empty()) {
      continue;
    }
    ColorValue color;
    color.r = SampleColorChannel(track.r, sampleTime, 0.0);
    color.g = SampleColorChannel(track.g, sampleTime, 0.0);
    color.b = SampleColorChannel(track.b, sampleTime, 0.0);
    color.a = SampleColorChannel(track.a, sampleTime, 1.0);
    out.colors[MakeChannelKey(track.target, track.property)] = color;
  }
  for (const FloatTrack& track : clip.numberTracks) {
    if (!track.curve.empty()) {
      out.numbers[MakeChannelKey(track.target, track.property)] = track.curve.evaluate(sampleTime);
    }
  }
}

void SampleDiscreteTracks(const Clip& clip, double sampleTime, ClipSample& out) {
  for (const VisibilityTrack& track : clip.visibilityTracks) {
    if (const VisibilityKey* key = SampleStepKey(track.keys, sampleTime)) {
      out.visibilities[track.target] = key->visible;
    }
  }
  for (const SpriteTrack& track : clip.spriteTracks) {
    if (const SpriteKey* key = SampleStepKey(track.keys, sampleTime)) {
      out.sprites[track.target] = key->spriteId;
    }
  }
  if (const DrawOrderKey* key = SampleStepKey(clip.drawOrderKeys, sampleTime)) {
    out.drawOrder = key->elementIds;
  }
}

double MaxCurveDuration(const Clip& clip) {
  double maxTime = 0.0;
  for (const TransformTrack& track : clip.transformTracks) {
    maxTime =
        std::max({maxTime, track.posX.duration(), track.posY.duration(), track.rotation.duration(),
                  track.scaleX.duration(), track.scaleY.duration()});
  }
  for (const FloatTrack& track : clip.opacityTracks) {
    maxTime = std::max(maxTime, track.curve.duration());
  }
  for (const ColorTrack& track : clip.colorTracks) {
    maxTime = std::max(
        {maxTime, track.r.duration(), track.g.duration(), track.b.duration(), track.a.duration()});
  }
  for (const FloatTrack& track : clip.numberTracks) {
    maxTime = std::max(maxTime, track.curve.duration());
  }
  return maxTime;
}

double MaxDiscreteDuration(const Clip& clip) {
  double maxTime = 0.0;
  for (const VisibilityTrack& track : clip.visibilityTracks) {
    if (!track.keys.empty()) {
      maxTime = std::max(maxTime, track.keys.back().time);
    }
  }
  for (const SpriteTrack& track : clip.spriteTracks) {
    if (!track.keys.empty()) {
      maxTime = std::max(maxTime, track.keys.back().time);
    }
  }
  if (!clip.drawOrderKeys.empty()) {
    maxTime = std::max(maxTime, clip.drawOrderKeys.back().time);
  }
  for (const ClipEvent& event : clip.events) {
    maxTime = std::max(maxTime, event.time);
  }
  return maxTime;
}

}  // namespace

Transform2d Transform2DValue::toParentFromLocal() const {
  return Transform2d::Scale(scale) * Transform2d::Rotate(rotationRadians) *
         Transform2d::Translate(position);
}

Transform2DValue Transform2DValue::Blend(const Transform2DValue& a, const Transform2DValue& b,
                                         double weight) {
  const double clampedWeight = std::clamp(weight, 0.0, 1.0);
  Transform2DValue result;
  result.position = a.position + (b.position - a.position) * clampedWeight;
  result.rotationRadians = LerpAngleRadians(a.rotationRadians, b.rotationRadians, clampedWeight);
  result.scale = a.scale + (b.scale - a.scale) * clampedWeight;
  result.authoredChannels = static_cast<std::uint8_t>(a.authoredChannels | b.authoredChannels);
  return result;
}

css::RGBA ColorValue::toRgba() const {
  return css::RGBA(css::RoundToChannel(r * 255.0), css::RoundToChannel(g * 255.0),
                   css::RoundToChannel(b * 255.0), css::RoundToChannel(a * 255.0));
}

std::string ColorValue::toHexString() const {
  return toRgba().toHexString();
}

ColorValue ColorValue::FromRgba(const css::RGBA& rgba) {
  return ColorValue{
      static_cast<double>(rgba.r) / 255.0,
      static_cast<double>(rgba.g) / 255.0,
      static_cast<double>(rgba.b) / 255.0,
      static_cast<double>(rgba.a) / 255.0,
  };
}

ColorValue ColorValue::Blend(const ColorValue& a, const ColorValue& b, double weight) {
  const double t = std::clamp(weight, 0.0, 1.0);
  return ColorValue{
      a.r + (b.r - a.r) * t,
      a.g + (b.g - a.g) * t,
      a.b + (b.b - a.b) * t,
      a.a + (b.a - a.a) * t,
  };
}

std::string MakeChannelKey(std::string_view target, std::string_view property) {
  if (property.empty()) {
    return std::string(target);
  }
  std::string key;
  key.reserve(target.size() + 1u + property.size());
  key.append(target);
  key.push_back(':');
  key.append(property);
  return key;
}

std::string_view TargetFromChannelKey(std::string_view channelKey) {
  const std::size_t sep = channelKey.find(':');
  if (sep == std::string_view::npos) {
    return channelKey;
  }
  return channelKey.substr(0, sep);
}

ClipSample BlendClipSamples(const ClipSample& base, const ClipSample& overlay, double weight,
                            const std::set<std::string, std::less<>>* allowedTargets) {
  const double w = std::clamp(weight, 0.0, 1.0);
  ClipSample out = base;
  if (w <= 0.0) {
    return out;
  }

  BlendTransformMap(overlay, w, allowedTargets, out);
  BlendScalarMaps(overlay, w, allowedTargets, out);
  if (w >= 0.5) {
    BlendDiscreteMaps(overlay, allowedTargets, out);
  }
  return out;
}

ClipSample AddClipSamples(const ClipSample& base, const ClipSample& additive, double weight,
                          const std::set<std::string, std::less<>>* allowedTargets) {
  const double w = std::clamp(weight, 0.0, 1.0);
  ClipSample out = base;
  if (w <= 0.0) {
    return out;
  }

  for (const auto& [target, delta] : additive.transforms) {
    if (!TargetAllowed(target, allowedTargets)) {
      continue;
    }
    auto& dst = out.transforms[target];
    if ((delta.authoredChannels & Transform2DValue::kPosX) != 0u) {
      dst.position.x += delta.position.x * w;
      dst.authoredChannels |= Transform2DValue::kPosX;
    }
    if ((delta.authoredChannels & Transform2DValue::kPosY) != 0u) {
      dst.position.y += delta.position.y * w;
      dst.authoredChannels |= Transform2DValue::kPosY;
    }
    if ((delta.authoredChannels & Transform2DValue::kRotation) != 0u) {
      dst.rotationRadians += delta.rotationRadians * w;
      dst.authoredChannels |= Transform2DValue::kRotation;
    }
    if ((delta.authoredChannels & Transform2DValue::kScaleX) != 0u) {
      dst.scale.x += (delta.scale.x - 1.0) * w;
      dst.authoredChannels |= Transform2DValue::kScaleX;
    }
    if ((delta.authoredChannels & Transform2DValue::kScaleY) != 0u) {
      dst.scale.y += (delta.scale.y - 1.0) * w;
      dst.authoredChannels |= Transform2DValue::kScaleY;
    }
  }

  for (const auto& [key, delta] : additive.numbers) {
    if (TargetAllowed(key, allowedTargets)) {
      out.numbers[key] += delta * w;
    }
  }
  return out;
}

double Clip::effectiveDuration() const {
  if (duration > 0.0 && std::isfinite(duration)) {
    return duration;
  }
  return std::max(MaxCurveDuration(*this), MaxDiscreteDuration(*this));
}

ClipSample Clip::sample(double time) const {
  ClipSample out;
  double sampleTime = std::isfinite(time) ? time : 0.0;
  const double total = effectiveDuration();
  if (total > 0.0) {
    if (loop) {
      sampleTime = std::fmod(sampleTime, total);
      if (sampleTime < 0.0) {
        sampleTime += total;
      }
    } else {
      sampleTime = std::clamp(sampleTime, 0.0, total);
    }
  } else {
    sampleTime = 0.0;
  }

  SampleTransformTracks(transformTracks, sampleTime, out);
  SampleScalarAndColorTracks(*this, sampleTime, out);
  SampleDiscreteTracks(*this, sampleTime, out);
  return out;
}

void Clip::collectEvents(double from, double to, bool includeFrom,
                         std::vector<const ClipEvent*>& out) const {
  for (const ClipEvent& event : events) {
    const bool afterStart = includeFrom ? (event.time >= from) : (event.time > from);
    if (afterStart && event.time <= to) {
      out.push_back(&event);
    }
  }
}

void Clip::sortDiscreteData() {
  for (VisibilityTrack& track : visibilityTracks) {
    std::stable_sort(
        track.keys.begin(), track.keys.end(),
        [](const VisibilityKey& a, const VisibilityKey& b) { return a.time < b.time; });
  }
  for (SpriteTrack& track : spriteTracks) {
    std::stable_sort(track.keys.begin(), track.keys.end(),
                     [](const SpriteKey& a, const SpriteKey& b) { return a.time < b.time; });
  }
  std::stable_sort(drawOrderKeys.begin(), drawOrderKeys.end(),
                   [](const DrawOrderKey& a, const DrawOrderKey& b) { return a.time < b.time; });
  std::stable_sort(events.begin(), events.end(),
                   [](const ClipEvent& a, const ClipEvent& b) { return a.time < b.time; });
}

}  // namespace donner::engine
