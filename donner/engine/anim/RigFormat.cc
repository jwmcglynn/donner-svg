#include "donner/engine/anim/RigFormat.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/engine/anim/JsonReader.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGPathElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::engine {
namespace {

constexpr double kDegreesToRadians = MathConstants<double>::kPi / 180.0;

bool IsTokenDelimiter(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',';
}

bool IsAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::string_view TrimAscii(std::string_view text) {
  while (!text.empty() && IsAsciiSpace(text.front())) {
    text.remove_prefix(1u);
  }
  while (!text.empty() && IsAsciiSpace(text.back())) {
    text.remove_suffix(1u);
  }
  return text;
}

std::vector<std::string_view> SplitWhitespace(std::string_view text) {
  std::vector<std::string_view> tokens;
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && IsTokenDelimiter(text[i])) {
      ++i;
    }
    const std::size_t start = i;
    while (i < text.size() && !IsTokenDelimiter(text[i])) {
      ++i;
    }
    if (i > start) {
      tokens.push_back(text.substr(start, i - start));
    }
  }
  return tokens;
}

std::optional<double> ParseDoubleOrStep(std::string_view raw) {
  const std::string_view s = TrimAscii(raw);
  if (s.empty()) {
    return std::nullopt;
  }
  if (s == "step" || s == "inf" || s == "Infinity") {
    return Curve::kStepSlope;
  }
  double value = 0.0;
  const char* begin = s.data();
  const char* end = s.data() + s.size();
  const auto res = std::from_chars(begin, end, value);
  if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

std::optional<double> ParseStrictFiniteDouble(std::string_view raw) {
  const auto val = ParseDoubleOrStep(raw);
  return (val.has_value() && std::isfinite(*val)) ? val : std::nullopt;
}

std::optional<Vector2d> ParseVector2String(std::string_view raw) {
  const auto tokens = SplitWhitespace(raw);
  if (tokens.size() != 2u) {
    return std::nullopt;
  }
  const auto x = ParseStrictFiniteDouble(tokens[0]);
  const auto y = ParseStrictFiniteDouble(tokens[1]);
  if (!x.has_value() || !y.has_value()) {
    return std::nullopt;
  }
  return Vector2d(*x, *y);
}

std::optional<bool> ParseBoolString(std::string_view raw) {
  const std::string_view s = TrimAscii(raw);
  if (s == "true" || s == "1") {
    return true;
  }
  if (s == "false" || s == "0") {
    return false;
  }
  return std::nullopt;
}

std::optional<CurveInterpolation> ParseInterpolationName(std::string_view raw) {
  const std::string_view s = TrimAscii(raw);
  if (s.empty() || s == "linear") {
    return CurveInterpolation::Linear;
  }
  if (s == "constant" || s == "step") {
    return CurveInterpolation::Constant;
  }
  if (s == "hermite") {
    return CurveInterpolation::Hermite;
  }
  if (s == "bezier") {
    return CurveInterpolation::Bezier;
  }
  return std::nullopt;
}

std::string_view InterpolationToString(CurveInterpolation mode) {
  switch (mode) {
    case CurveInterpolation::Constant: return "constant";
    case CurveInterpolation::Linear: return "linear";
    case CurveInterpolation::Hermite: return "hermite";
    case CurveInterpolation::Bezier: return "bezier";
  }
  return "linear";
}

bool IsAnimElement(const svg::SVGElement& element) {
  const std::optional<RcString> uri = element.namespaceUri();
  return uri.has_value() && std::string_view(*uri) == kAnimNamespaceUri;
}

std::optional<std::string> PlainAttr(const svg::SVGElement& element, std::string_view name) {
  if (const auto val = element.getAttribute(xml::XMLQualifiedNameRef(name)); val.has_value()) {
    return std::string(std::string_view(*val));
  }
  return std::nullopt;
}

std::optional<std::string> AnimNsAttr(const svg::SVGElement& element, std::string_view localName) {
  for (const xml::XMLQualifiedNameRef& attr : element.attributes()) {
    if (attr.name != localName || attr.namespacePrefix.empty()) {
      continue;
    }
    const std::optional<RcString> uri = element.lookupNamespaceUri(attr.namespacePrefix);
    if (uri.has_value() && std::string_view(*uri) == kAnimNamespaceUri) {
      if (const auto val = element.getAttribute(attr); val.has_value()) {
        return std::string(std::string_view(*val));
      }
    }
  }
  return std::nullopt;
}

Expected<double, AnimError> ParseOptDoubleAttr(const svg::SVGElement& elem, std::string_view attr,
                                               double fallback) {
  const auto text = PlainAttr(elem, attr);
  if (!text.has_value()) {
    return fallback;
  }
  const auto val = ParseStrictFiniteDouble(*text);
  if (!val.has_value()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue,
                                "Invalid numeric attribute '" + std::string(attr) + "'"});
  }
  return *val;
}

struct RawBoneDecl {
  std::string id;
  std::string parentId;
  Bone bone;
};

Expected<Vector2d, AnimError> ParseBoneRestPosition(const svg::SVGElement& elem) {
  if (const auto posText = PlainAttr(elem, "position"); posText.has_value()) {
    const auto pos = ParseVector2String(*posText);
    if (!pos.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:bone position"});
    }
    return *pos;
  }
  auto x = ParseOptDoubleAttr(elem, "x", 0.0);
  if (!x.has_value()) {
    return Unexpected(x.error());
  }
  auto y = ParseOptDoubleAttr(elem, "y", 0.0);
  if (!y.has_value()) {
    return Unexpected(y.error());
  }
  return Vector2d(*x, *y);
}

Expected<void, AnimError> ParseBoneRotationLimits(const svg::SVGElement& elem, Bone& bone) {
  if (const auto minRot = PlainAttr(elem, "min-rotation"); minRot.has_value()) {
    const auto deg = ParseStrictFiniteDouble(*minRot);
    if (!deg.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid min-rotation"});
    }
    bone.minRotationRadians = *deg * kDegreesToRadians;
  }
  if (const auto maxRot = PlainAttr(elem, "max-rotation"); maxRot.has_value()) {
    const auto deg = ParseStrictFiniteDouble(*maxRot);
    if (!deg.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid max-rotation"});
    }
    bone.maxRotationRadians = *deg * kDegreesToRadians;
  }
  return {};
}

Expected<void, AnimError> ParseBoneGeometryAttrs(const svg::SVGElement& elem, const std::string& id,
                                                 Bone& bone) {
  auto rotDeg = ParseOptDoubleAttr(elem, "rotation", 0.0);
  auto len = ParseOptDoubleAttr(elem, "length", 0.0);
  auto sx = ParseOptDoubleAttr(elem, "scale-x", 1.0);
  auto sy = ParseOptDoubleAttr(elem, "scale-y", 1.0);
  if (!rotDeg || !len || !sx || !sy || *len < 0.0) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue,
                                "Invalid rotation/length/scale on anim:bone '" + id + "'"});
  }
  bone.restRotationRadians = *rotDeg * kDegreesToRadians;
  bone.length = *len;
  bone.restScale = Vector2d(*sx, *sy);
  return {};
}

Expected<RawBoneDecl, AnimError> ParseSvgBoneDecl(const svg::SVGElement& elem) {
  const auto id = PlainAttr(elem, "id");
  if (!id.has_value() || id->empty()) {
    return Unexpected(AnimError{AnimErrorCode::MissingField, "anim:bone requires non-empty id"});
  }
  RawBoneDecl decl;
  decl.id = *id;
  decl.bone.id = *id;
  if (const auto parent = PlainAttr(elem, "parent"); parent.has_value() && !parent->empty()) {
    decl.parentId = parent->front() == '#' ? parent->substr(1u) : *parent;
  }

  auto pos = ParseBoneRestPosition(elem);
  if (!pos.has_value()) {
    return Unexpected(pos.error());
  }
  decl.bone.restPosition = *pos;

  if (auto geomErr = ParseBoneGeometryAttrs(elem, *id, decl.bone); !geomErr.has_value()) {
    return Unexpected(geomErr.error());
  }
  if (auto limErr = ParseBoneRotationLimits(elem, decl.bone); !limErr.has_value()) {
    return Unexpected(limErr.error());
  }
  return decl;
}

Expected<void, AnimError> BuildBoneOrder(
    const std::vector<RawBoneDecl>& decls,
    const std::map<std::string, std::size_t, std::less<>>& declIndexById,
    std::vector<std::size_t>& order) {
  std::vector<int> state(decls.size(), 0);
  for (std::size_t start = 0; start < decls.size(); ++start) {
    if (state[start] == 2) {
      continue;
    }
    std::vector<std::size_t> chain;
    std::size_t curr = start;
    while (state[curr] == 0) {
      state[curr] = 1;
      chain.push_back(curr);
      if (decls[curr].parentId.empty()) {
        break;
      }
      const std::size_t parentIdx = declIndexById.at(decls[curr].parentId);
      if (state[parentIdx] == 1) {
        return Unexpected(
            AnimError{AnimErrorCode::CycleDetected,
                      "Cycle detected in bone hierarchy involving '" + decls[curr].id + "'"});
      }
      curr = parentIdx;
    }
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      state[*it] = 2;
      order.push_back(*it);
    }
  }
  return {};
}

Expected<void, AnimError> AddTopologicalBones(const std::vector<RawBoneDecl>& decls,
                                              Skeleton2D& skeleton) {
  std::map<std::string, std::size_t, std::less<>> declIndexById;
  for (std::size_t i = 0; i < decls.size(); ++i) {
    if (!declIndexById.emplace(decls[i].id, i).second) {
      return Unexpected(
          AnimError{AnimErrorCode::DuplicateId, "Duplicate bone id '" + decls[i].id + "'"});
    }
  }
  for (const RawBoneDecl& decl : decls) {
    if (!decl.parentId.empty() && declIndexById.find(decl.parentId) == declIndexById.end()) {
      return Unexpected(
          AnimError{AnimErrorCode::UnknownReference,
                    "Bone '" + decl.id + "' references unknown parent '" + decl.parentId + "'"});
    }
  }
  std::vector<std::size_t> order;
  order.reserve(decls.size());
  if (auto err = BuildBoneOrder(decls, declIndexById, order); !err.has_value()) {
    return Unexpected(err.error());
  }
  for (std::size_t idx : order) {
    Bone bone = decls[idx].bone;
    bone.parentIndex =
        decls[idx].parentId.empty() ? -1 : skeleton.findBoneIndex(decls[idx].parentId);
    skeleton.addBone(std::move(bone));
  }
  return {};
}

int BendSignFromDouble(double bend) {
  return bend < 0.0 ? -1 : (bend > 0.0 ? 1 : 0);
}

Expected<void, AnimError> ParseSvgIk(const svg::SVGElement& elem, Skeleton2D& skeleton) {
  const auto id = PlainAttr(elem, "id");
  const auto upperId = PlainAttr(elem, "upper");
  const auto lowerId = PlainAttr(elem, "lower");
  const auto targetStr = PlainAttr(elem, "target");
  if (!id || id->empty() || !upperId || !lowerId || !targetStr) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "anim:ik requires id, upper, lower, and target"});
  }
  const int upperIdx = skeleton.findBoneIndex(*upperId);
  const int lowerIdx = skeleton.findBoneIndex(*lowerId);
  if (upperIdx < 0 || lowerIdx < 0) {
    return Unexpected(
        AnimError{AnimErrorCode::UnknownReference, "anim:ik '" + *id + "' unknown bone"});
  }
  const auto target = ParseVector2String(*targetStr);
  const auto bend = ParseOptDoubleAttr(elem, "bend", 1.0);
  const auto weight = ParseOptDoubleAttr(elem, "weight", 1.0);
  if (!target || !bend || !weight) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Invalid numeric value in anim:ik '" + *id + "'"});
  }
  skeleton.addTwoBoneIk(TwoBoneIkConstraint{
      .id = *id,
      .upperBoneIndex = upperIdx,
      .lowerBoneIndex = lowerIdx,
      .targetPosition = *target,
      .bendDirection = BendSignFromDouble(*bend),
      .weight = std::clamp(*weight, 0.0, 1.0),
  });
  return {};
}

Expected<void, AnimError> ParseSvgLookAt(const svg::SVGElement& elem, Skeleton2D& skeleton) {
  const auto id = PlainAttr(elem, "id");
  const auto boneId = PlainAttr(elem, "bone");
  const auto targetStr = PlainAttr(elem, "target");
  if (!id || id->empty() || !boneId || !targetStr) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "anim:lookat requires id, bone, and target"});
  }
  const int boneIdx = skeleton.findBoneIndex(*boneId);
  if (boneIdx < 0) {
    return Unexpected(
        AnimError{AnimErrorCode::UnknownReference, "anim:lookat '" + *id + "' unknown bone"});
  }
  const auto target = ParseVector2String(*targetStr);
  const auto offsetDeg = ParseOptDoubleAttr(elem, "offset", 0.0);
  const auto weight = ParseOptDoubleAttr(elem, "weight", 1.0);
  if (!target || !offsetDeg || !weight) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:lookat '" + *id + "'"});
  }
  skeleton.addLookAt(LookAtConstraint{
      .id = *id,
      .boneIndex = boneIdx,
      .targetPosition = *target,
      .aimOffsetRadians = *offsetDeg * kDegreesToRadians,
      .weight = std::clamp(*weight, 0.0, 1.0),
  });
  return {};
}

Expected<SpringConstraint, AnimError> ParseSvgSpringParams(const svg::SVGElement& elem,
                                                           const std::string& id, int boneIdx) {
  const auto stiffness = ParseOptDoubleAttr(elem, "stiffness", 120.0);
  const auto damping = ParseOptDoubleAttr(elem, "damping", 12.0);
  const auto gravity = ParseOptDoubleAttr(elem, "gravity", 0.0);
  const auto maxDeg = ParseOptDoubleAttr(elem, "max-angle", 70.0);
  const auto weight = ParseOptDoubleAttr(elem, "weight", 1.0);
  if (!stiffness || !damping || !gravity || !maxDeg || !weight) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:spring '" + id + "'"});
  }
  if (*stiffness < 0.0 || *damping < 0.0 || *maxDeg < 0.0) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Negative spring parameter on '" + id + "'"});
  }
  return SpringConstraint{
      .id = id,
      .boneIndex = boneIdx,
      .stiffness = *stiffness,
      .damping = *damping,
      .gravity = *gravity,
      .maxAngleRadians = *maxDeg * kDegreesToRadians,
      .weight = std::clamp(*weight, 0.0, 1.0),
  };
}

Expected<void, AnimError> ParseSvgSpring(const svg::SVGElement& elem, Skeleton2D& skeleton) {
  const auto id = PlainAttr(elem, "id");
  const auto boneId = PlainAttr(elem, "bone");
  if (!id || id->empty() || !boneId) {
    return Unexpected(AnimError{AnimErrorCode::MissingField, "anim:spring requires id and bone"});
  }
  const int boneIdx = skeleton.findBoneIndex(*boneId);
  if (boneIdx < 0) {
    return Unexpected(
        AnimError{AnimErrorCode::UnknownReference, "anim:spring '" + *id + "' unknown bone"});
  }
  auto spring = ParseSvgSpringParams(elem, *id, boneIdx);
  if (!spring.has_value()) {
    return Unexpected(spring.error());
  }
  skeleton.addSpring(std::move(*spring));
  return {};
}

Expected<void, AnimError> ParseSvgSlot(const svg::SVGElement& elem, const AnimLimits& limits,
                                       Skeleton2D& skeleton) {
  const auto name = PlainAttr(elem, "name");
  if (!name || name->empty()) {
    return Unexpected(AnimError{AnimErrorCode::MissingField, "anim:slot requires non-empty name"});
  }
  if (skeleton.slots().size() >= limits.maxSlots) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Slot count exceeds limit"});
  }
  Slot slot;
  slot.name = *name;
  if (const auto optionsStr = PlainAttr(elem, "options"); optionsStr.has_value()) {
    const auto tokens = SplitWhitespace(*optionsStr);
    if (tokens.size() > limits.maxSlotOptions) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Slot option count exceeds limit"});
    }
    for (std::string_view tok : tokens) {
      slot.optionElementIds.emplace_back(tok);
    }
  }
  if (const auto def = PlainAttr(elem, "default"); def.has_value()) {
    slot.activeElementId = *def;
  } else if (!slot.optionElementIds.empty()) {
    slot.activeElementId = slot.optionElementIds.front();
  }
  skeleton.addSlot(std::move(slot));
  return {};
}

Expected<void, AnimError> ParseSvgKeyTangents(const svg::SVGElement& keyElem, double valueScale,
                                              CurveKey& key) {
  if (const auto inSlope = PlainAttr(keyElem, "in-slope"); inSlope.has_value()) {
    const auto parsed = ParseDoubleOrStep(*inSlope);
    if (!parsed.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid in-slope on anim:key"});
    }
    key.inSlope = std::isinf(*parsed) ? *parsed : (*parsed * valueScale);
  }
  if (const auto outSlope = PlainAttr(keyElem, "out-slope"); outSlope.has_value()) {
    const auto parsed = ParseDoubleOrStep(*outSlope);
    if (!parsed.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid out-slope on anim:key"});
    }
    key.outSlope = std::isinf(*parsed) ? *parsed : (*parsed * valueScale);
  }
  if (const auto outB = PlainAttr(keyElem, "out-bezier"); outB.has_value()) {
    const auto pt = ParseVector2String(*outB);
    if (!pt.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid out-bezier on anim:key"});
    }
    key.outBezier = *pt;
  }
  if (const auto inB = PlainAttr(keyElem, "in-bezier"); inB.has_value()) {
    const auto pt = ParseVector2String(*inB);
    if (!pt.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid in-bezier on anim:key"});
    }
    key.inBezier = *pt;
  }
  return {};
}

Expected<CurveKey, AnimError> ParseSvgCurveKey(const svg::SVGElement& keyElem, double valueScale,
                                               std::string_view valueAttrName) {
  const auto time = ParseStrictFiniteDouble(PlainAttr(keyElem, "time").value_or(""));
  const auto value = ParseStrictFiniteDouble(PlainAttr(keyElem, valueAttrName).value_or(""));
  const auto interp = ParseInterpolationName(PlainAttr(keyElem, "interp").value_or("linear"));
  if (!time || !value || !interp || *time < 0.0) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:key attributes"});
  }
  CurveKey key;
  key.time = *time;
  key.value = *value * valueScale;
  key.interpolation = *interp;
  if (auto err = ParseSvgKeyTangents(keyElem, valueScale, key); !err.has_value()) {
    return Unexpected(err.error());
  }
  return key;
}

Expected<void, AnimError> AddSvgTransformKey(const svg::SVGElement& keyElem,
                                             TransformTrack& track) {
  struct ChannelSpec {
    std::string_view attr;
    double scale;
    Curve* curve;
  };
  const std::array<ChannelSpec, 5> specs = {{
      {"x", 1.0, &track.posX},
      {"y", 1.0, &track.posY},
      {"rotation", kDegreesToRadians, &track.rotation},
      {"scale-x", 1.0, &track.scaleX},
      {"scale-y", 1.0, &track.scaleY},
  }};
  for (const ChannelSpec& spec : specs) {
    if (!PlainAttr(keyElem, spec.attr).has_value()) {
      continue;
    }
    auto key = ParseSvgCurveKey(keyElem, spec.scale, spec.attr);
    if (!key.has_value()) {
      return Unexpected(key.error());
    }
    spec.curve->addKey(*key);
  }
  return {};
}

Expected<void, AnimError> ParseSvgTransformTrack(const svg::SVGElement& trackElem,
                                                 std::string target, const AnimLimits& limits,
                                                 Clip& clip) {
  TransformTrack track{.target = std::move(target)};
  std::size_t keyCount = 0;
  for (std::optional<svg::SVGElement> child = trackElem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child) || child->tagName().name != "key") {
      continue;
    }
    if (++keyCount > limits.maxKeysPerTrack) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Track key count exceeds limit"});
    }
    if (auto err = AddSvgTransformKey(*child, track); !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  clip.transformTracks.push_back(std::move(track));
  return {};
}

Expected<void, AnimError> ParseSvgScalarTrack(const svg::SVGElement& trackElem,
                                              std::string_view type, std::string target,
                                              const AnimLimits& limits, Clip& clip) {
  FloatTrack track;
  track.target = std::move(target);
  track.property = PlainAttr(trackElem, "property").value_or("");
  std::size_t keyCount = 0;
  for (std::optional<svg::SVGElement> child = trackElem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child) || child->tagName().name != "key") {
      continue;
    }
    if (++keyCount > limits.maxKeysPerTrack) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Track key count exceeds limit"});
    }
    auto key = ParseSvgCurveKey(*child, 1.0, "value");
    if (!key.has_value()) {
      return Unexpected(key.error());
    }
    track.curve.addKey(*key);
  }
  if (type == "opacity") {
    clip.opacityTracks.push_back(std::move(track));
  } else {
    clip.numberTracks.push_back(std::move(track));
  }
  return {};
}

Expected<void, AnimError> ParseSvgDiscreteTrack(const svg::SVGElement& trackElem,
                                                std::string_view type, std::string target,
                                                const AnimLimits& limits, Clip& clip) {
  std::size_t keyCount = 0;
  VisibilityTrack visTrack{.target = target};
  SpriteTrack spriteTrack{.target = std::move(target)};
  for (std::optional<svg::SVGElement> child = trackElem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child) || child->tagName().name != "key") {
      continue;
    }
    if (++keyCount > limits.maxKeysPerTrack) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Track key count exceeds limit"});
    }
    const auto time = ParseStrictFiniteDouble(PlainAttr(*child, "time").value_or(""));
    if (!time || *time < 0.0) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Invalid time on discrete anim:key"});
    }
    if (type == "visibility") {
      const auto vis = ParseBoolString(PlainAttr(*child, "visible").value_or(""));
      if (!vis) {
        return Unexpected(
            AnimError{AnimErrorCode::InvalidValue, "Invalid visible value on anim:key"});
      }
      visTrack.keys.push_back(VisibilityKey{*time, *vis});
    } else {
      const auto sprite = PlainAttr(*child, "sprite");
      if (!sprite) {
        return Unexpected(
            AnimError{AnimErrorCode::MissingField, "sprite anim:key requires sprite attribute"});
      }
      spriteTrack.keys.push_back(SpriteKey{*time, *sprite});
    }
  }
  if (type == "visibility") {
    clip.visibilityTracks.push_back(std::move(visTrack));
  } else {
    clip.spriteTracks.push_back(std::move(spriteTrack));
  }
  return {};
}

Expected<void, AnimError> ParseSvgColorTrack(const svg::SVGElement& trackElem, std::string target,
                                             const AnimLimits& limits, Clip& clip) {
  ColorTrack track;
  track.target = std::move(target);
  track.property = PlainAttr(trackElem, "property").value_or("");
  std::size_t keyCount = 0;
  for (std::optional<svg::SVGElement> child = trackElem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child) || child->tagName().name != "key") {
      continue;
    }
    if (++keyCount > limits.maxKeysPerTrack) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Track key count exceeds limit"});
    }
    const auto t = ParseStrictFiniteDouble(PlainAttr(*child, "time").value_or(""));
    const auto r = ParseOptDoubleAttr(*child, "r", 0.0);
    const auto g = ParseOptDoubleAttr(*child, "g", 0.0);
    const auto b = ParseOptDoubleAttr(*child, "b", 0.0);
    const auto a = ParseOptDoubleAttr(*child, "a", 1.0);
    if (!t || *t < 0.0 || !r || !g || !b || !a) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid color anim:key"});
    }
    track.r.addKey(CurveKey{.time = *t, .value = *r});
    track.g.addKey(CurveKey{.time = *t, .value = *g});
    track.b.addKey(CurveKey{.time = *t, .value = *b});
    track.a.addKey(CurveKey{.time = *t, .value = *a});
  }
  clip.colorTracks.push_back(std::move(track));
  return {};
}

Expected<void, AnimError> ParseSvgTrack(const svg::SVGElement& child, const AnimLimits& limits,
                                        std::size_t& trackCount, Clip& clip) {
  if (++trackCount > limits.maxTracksPerClip) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Track count exceeds limit"});
  }
  const auto type = PlainAttr(child, "type");
  const auto target = PlainAttr(child, "target");
  if (!type || !target || target->empty()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "anim:track requires type and target"});
  }
  if (*type == "transform") {
    return ParseSvgTransformTrack(child, *target, limits, clip);
  }
  if (*type == "opacity" || *type == "number") {
    return ParseSvgScalarTrack(child, *type, *target, limits, clip);
  }
  if (*type == "color") {
    return ParseSvgColorTrack(child, *target, limits, clip);
  }
  if (*type == "visibility" || *type == "sprite") {
    return ParseSvgDiscreteTrack(child, *type, *target, limits, clip);
  }
  return Unexpected(
      AnimError{AnimErrorCode::InvalidValue, "Unsupported anim:track type '" + *type + "'"});
}

Expected<void, AnimError> ParseSvgEvent(const svg::SVGElement& child, const AnimLimits& limits,
                                        Clip& clip) {
  if (clip.events.size() >= limits.maxEventsPerClip) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Event count exceeds limit"});
  }
  const auto name = PlainAttr(child, "name");
  const auto time = ParseStrictFiniteDouble(PlainAttr(child, "time").value_or(""));
  const auto x = ParseOptDoubleAttr(child, "x", 0.0);
  const auto y = ParseOptDoubleAttr(child, "y", 0.0);
  if (!name || name->empty() || !time || *time < 0.0 || !x || !y) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:event attributes"});
  }
  clip.events.push_back(
      ClipEvent{*name, *time, Vector2d(*x, *y), PlainAttr(child, "payload").value_or("")});
  return {};
}

Expected<void, AnimError> ParseSvgDrawOrder(const svg::SVGElement& child, const AnimLimits& limits,
                                            Clip& clip) {
  const auto time = ParseOptDoubleAttr(child, "time", 0.0);
  const auto tokens = SplitWhitespace(PlainAttr(child, "order").value_or(""));
  if (!time || *time < 0.0 || tokens.size() > limits.maxDrawOrderElements) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid anim:draw-order"});
  }
  DrawOrderKey key{.time = *time};
  for (std::string_view tok : tokens) {
    key.elementIds.emplace_back(tok);
  }
  clip.drawOrderKeys.push_back(std::move(key));
  return {};
}

Expected<void, AnimError> ParseSvgClipChild(const svg::SVGElement& child, const AnimLimits& limits,
                                            std::size_t& trackCount, Clip& clip) {
  const RcString tag = child.tagName().name;
  if (tag == "track") {
    return ParseSvgTrack(child, limits, trackCount, clip);
  }
  if (tag == "event") {
    return ParseSvgEvent(child, limits, clip);
  }
  if (tag == "draw-order") {
    return ParseSvgDrawOrder(child, limits, clip);
  }
  return {};
}

Expected<Clip, AnimError> ParseSvgClip(const svg::SVGElement& elem, const AnimLimits& limits) {
  const auto name = PlainAttr(elem, "name");
  if (!name || name->empty()) {
    return Unexpected(AnimError{AnimErrorCode::MissingField, "anim:clip requires non-empty name"});
  }
  const auto duration = ParseOptDoubleAttr(elem, "duration", 0.0);
  const auto loop = ParseBoolString(PlainAttr(elem, "loop").value_or("false"));
  if (!duration || *duration < 0.0 || !loop) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue,
                                "Invalid duration/loop on anim:clip '" + *name + "'"});
  }
  Clip clip;
  clip.name = *name;
  clip.duration = *duration;
  clip.loop = *loop;
  std::size_t trackCount = 0;
  for (std::optional<svg::SVGElement> child = elem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child)) {
      continue;
    }
    if (auto err = ParseSvgClipChild(*child, limits, trackCount, clip); !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  clip.sortDiscreteData();
  return clip;
}

Expected<VertexInfluence, AnimError> ParseWeightPairList(std::string_view pairsText,
                                                         const Skeleton2D& skeleton) {
  const auto pairs = SplitWhitespace(pairsText);
  if (pairs.size() > VertexInfluence::kMaxInfluences) {
    return Unexpected(
        AnimError{AnimErrorCode::LimitExceeded, "At most 4 bone weights allowed per point"});
  }
  VertexInfluence influence;
  for (std::string_view pair : pairs) {
    const std::size_t eq = pair.find('=');
    if (eq == std::string_view::npos) {
      return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "anim:weights pair missing '='"});
    }
    const int boneIdx = skeleton.findBoneIndex(TrimAscii(pair.substr(0, eq)));
    const auto w = ParseStrictFiniteDouble(pair.substr(eq + 1u));
    if (boneIdx < 0) {
      return Unexpected(AnimError{AnimErrorCode::UnknownReference, "Unknown bone in anim:weights"});
    }
    if (!w || *w < 0.0) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Negative or non-finite weight in anim:weights"});
    }
    influence.add(boneIdx, *w);
  }
  influence.normalize();
  return influence;
}

Expected<void, AnimError> ParseExplicitWeights(std::string_view weightsStr,
                                               const Skeleton2D& skeleton,
                                               SkinnedPathBinding& skin) {
  std::size_t start = 0;
  while (start < weightsStr.size()) {
    const std::size_t semi = weightsStr.find(';', start);
    const std::size_t len =
        (semi == std::string_view::npos) ? std::string_view::npos : semi - start;
    const std::string_view entry = TrimAscii(weightsStr.substr(start, len));
    start = (semi == std::string_view::npos) ? weightsStr.size() : semi + 1u;
    if (entry.empty()) {
      continue;
    }
    const std::size_t colon = entry.find(':');
    if (colon == std::string_view::npos) {
      return Unexpected(AnimError{AnimErrorCode::InvalidSyntax, "anim:weights entry missing ':'"});
    }
    const auto ptIdxD = ParseStrictFiniteDouble(entry.substr(0, colon));
    if (!ptIdxD || *ptIdxD < 0.0 || std::floor(*ptIdxD) != *ptIdxD) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Invalid point index in anim:weights"});
    }
    auto influence = ParseWeightPairList(entry.substr(colon + 1u), skeleton);
    if (!influence.has_value()) {
      return Unexpected(influence.error());
    }
    const std::size_t ptIdx = static_cast<std::size_t>(*ptIdxD);
    if (ptIdx >= skin.influences.size()) {
      skin.influences.resize(ptIdx + 1u);
    }
    skin.influences[ptIdx] = *influence;
  }
  skin.hasExplicitWeights = true;
  return {};
}

Expected<void, AnimError> CollectRigidBindingAttr(const svg::SVGElement& elem,
                                                  const std::string& elemId,
                                                  const std::string& boneAttr,
                                                  const AnimLimits& limits, Skeleton2D& skeleton) {
  if (elemId.empty()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "Element with anim:bone must have an id"});
  }
  if (skeleton.rigidBindings().size() >= limits.maxRigidBindings) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Rigid binding count exceeds limit"});
  }
  const int boneIdx = skeleton.findBoneIndex(boneAttr);
  if (boneIdx < 0) {
    return Unexpected(AnimError{AnimErrorCode::UnknownReference,
                                "anim:bone references unknown bone '" + boneAttr + "'"});
  }
  skeleton.addRigidBinding(RigidBinding{.elementId = elemId, .boneIndex = boneIdx});
  return {};
}

Expected<void, AnimError> ParseSkinBoneFilter(std::string_view skinAttr, const Skeleton2D& skeleton,
                                              SkinnedPathBinding& skin) {
  if (TrimAscii(skinAttr) == "auto") {
    return {};
  }
  for (std::string_view boneName : SplitWhitespace(skinAttr)) {
    const int idx = skeleton.findBoneIndex(boneName);
    if (idx < 0) {
      return Unexpected(
          AnimError{AnimErrorCode::UnknownReference,
                    "anim:skin references unknown bone '" + std::string(boneName) + "'"});
    }
    skin.allowedBoneIndices.push_back(idx);
  }
  return {};
}

Expected<void, AnimError> CollectSkinBindingAttr(
    const svg::SVGElement& elem, const std::string& elemId, const std::string& skinAttr,
    const AnimLimits& limits, std::size_t& totalSkinnedPoints, Skeleton2D& skeleton) {
  if (elemId.empty() || !elem.isa<svg::SVGPathElement>()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "anim:skin requires a <path> element with id"});
  }
  if (skeleton.skinnedPathBindings().size() >= limits.maxSkinnedPaths) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Skinned path count exceeds limit"});
  }
  const auto segs =
      elem.cast<svg::SVGPathElement>().getPathData(svg::SVGPathDataOptions{.normalize = true});
  std::size_t estimatedPoints = 0;
  for (const svg::SVGPathSegment& seg : segs) {
    estimatedPoints += seg.values.size() / 2u;
  }
  if (estimatedPoints > limits.maxSkinnedPointsPerPath ||
      totalSkinnedPoints + estimatedPoints > limits.maxTotalSkinnedPoints) {
    return Unexpected(
        AnimError{AnimErrorCode::LimitExceeded, "Skinned path point count exceeds limit"});
  }
  totalSkinnedPoints += estimatedPoints;

  SkinnedPathBinding skin{.elementId = elemId};
  if (auto filterErr = ParseSkinBoneFilter(skinAttr, skeleton, skin); !filterErr.has_value()) {
    return Unexpected(filterErr.error());
  }
  if (const auto weightsAttr = AnimNsAttr(elem, "weights"); weightsAttr.has_value()) {
    if (auto err = ParseExplicitWeights(*weightsAttr, skeleton, skin); !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  skeleton.addSkinnedPathBinding(std::move(skin));
  return {};
}

void CollectSlotAndColorAttrs(const svg::SVGElement& elem, const std::string& elemId,
                              Skeleton2D& skeleton) {
  if (elemId.empty()) {
    return;
  }
  if (const auto slotAttr = AnimNsAttr(elem, "slot"); slotAttr.has_value() && !slotAttr->empty()) {
    const bool isDefault =
        ParseBoolString(AnimNsAttr(elem, "slot-default").value_or("false")).value_or(false);
    skeleton.addSlotOption(*slotAttr, elemId, isDefault);
  }
  if (const auto fillVar = AnimNsAttr(elem, "fill-var"); fillVar.has_value()) {
    skeleton.addColorVariableBinding(ColorVariableBinding{elemId, "fill", *fillVar});
  }
  if (const auto strokeVar = AnimNsAttr(elem, "stroke-var"); strokeVar.has_value()) {
    skeleton.addColorVariableBinding(ColorVariableBinding{elemId, "stroke", *strokeVar});
  }
}

Expected<void, AnimError> CollectElementBindings(const svg::SVGElement& elem,
                                                 const AnimLimits& limits,
                                                 std::size_t& totalSkinnedPoints,
                                                 Skeleton2D& skeleton) {
  const std::string elemId(std::string_view(elem.id()));
  if (const auto boneAttr = AnimNsAttr(elem, "bone"); boneAttr.has_value()) {
    if (auto err = CollectRigidBindingAttr(elem, elemId, *boneAttr, limits, skeleton);
        !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  if (const auto skinAttr = AnimNsAttr(elem, "skin"); skinAttr.has_value()) {
    if (auto err =
            CollectSkinBindingAttr(elem, elemId, *skinAttr, limits, totalSkinnedPoints, skeleton);
        !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  CollectSlotAndColorAttrs(elem, elemId, skeleton);

  for (std::optional<svg::SVGElement> child = elem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (auto err = CollectElementBindings(*child, limits, totalSkinnedPoints, skeleton);
        !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  return {};
}

Expected<void, AnimError> ParseSvgColorVar(const svg::SVGElement& child, const AnimLimits& limits,
                                           std::size_t& colorVarCount, Skeleton2D& skeleton) {
  if (++colorVarCount > limits.maxColorVariables) {
    return Unexpected(
        AnimError{AnimErrorCode::LimitExceeded, "Color variable count exceeds limit"});
  }
  const auto name = PlainAttr(child, "name");
  const auto value = PlainAttr(child, "value");
  if (!name || name->empty() || !value) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "anim:color-var requires name and value"});
  }
  skeleton.setColorVariable(*name, *value);
  return {};
}

Expected<void, AnimError> ParseSvgEmbeddedClip(const svg::SVGElement& child,
                                               const AnimLimits& limits, LoadedRig& out) {
  if (out.clips.size() >= limits.maxClips) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Clip count exceeds limit"});
  }
  auto clip = ParseSvgClip(child, limits);
  if (!clip.has_value()) {
    return Unexpected(clip.error());
  }
  if (!out.clips.emplace(clip->name, std::move(*clip)).second) {
    return Unexpected(AnimError{AnimErrorCode::DuplicateId, "Duplicate clip name"});
  }
  return {};
}

Expected<void, AnimError> ParsePostBoneElement(const svg::SVGElement& child,
                                               const AnimLimits& limits,
                                               std::size_t& constraintCount,
                                               std::size_t& colorVarCount, LoadedRig& out) {
  const RcString tag = child.tagName().name;
  if (tag == "ik" || tag == "lookat" || tag == "spring") {
    if (++constraintCount > limits.maxConstraints) {
      return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Constraint count exceeds limit"});
    }
    return tag == "ik" ? ParseSvgIk(child, out.skeleton)
                       : (tag == "lookat" ? ParseSvgLookAt(child, out.skeleton)
                                          : ParseSvgSpring(child, out.skeleton));
  }
  if (tag == "slot") {
    return ParseSvgSlot(child, limits, out.skeleton);
  }
  if (tag == "color-var") {
    return ParseSvgColorVar(child, limits, colorVarCount, out.skeleton);
  }
  if (tag == "clip") {
    return ParseSvgEmbeddedClip(child, limits, out);
  }
  out.warnings.push_back(
      AnimDiagnostic{"Ignoring unknown anim element '" + std::string(tag) + "'"});
  return {};
}

Expected<void, AnimError> ParseRigChildren(const svg::SVGElement& rigElem, const AnimLimits& limits,
                                           LoadedRig& out) {
  std::vector<RawBoneDecl> boneDecls;
  std::vector<svg::SVGElement> postBoneElems;

  for (std::optional<svg::SVGElement> child = rigElem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (!IsAnimElement(*child)) {
      continue;
    }
    if (child->tagName().name == "bone") {
      if (boneDecls.size() >= limits.maxBones) {
        return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Bone count exceeds limit"});
      }
      auto decl = ParseSvgBoneDecl(*child);
      if (!decl.has_value()) {
        return Unexpected(decl.error());
      }
      boneDecls.push_back(std::move(*decl));
    } else {
      postBoneElems.push_back(*child);
    }
  }

  if (auto err = AddTopologicalBones(boneDecls, out.skeleton); !err.has_value()) {
    return Unexpected(err.error());
  }

  std::size_t constraintCount = 0;
  std::size_t colorVarCount = 0;
  for (const svg::SVGElement& child : postBoneElems) {
    if (auto err = ParsePostBoneElement(child, limits, constraintCount, colorVarCount, out);
        !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  return {};
}

std::optional<svg::SVGElement> FindRigElement(const svg::SVGElement& elem) {
  if (IsAnimElement(elem) && elem.tagName().name == "rig") {
    return elem;
  }
  for (std::optional<svg::SVGElement> child = elem.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (auto found = FindRigElement(*child); found.has_value()) {
      return found;
    }
  }
  return std::nullopt;
}

Expected<double, AnimError> ParseJsonSlopeField(const AnimJsonValue& val, double scale) {
  if (val.isString() && *val.asString() == "step") {
    return Curve::kStepSlope;
  }
  if (val.isNumber()) {
    return *val.asNumber() * scale;
  }
  return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid JSON slope value"});
}

Expected<Vector2d, AnimError> ParseJsonVec2Array(const AnimJsonValue& val) {
  const auto* arr = val.asArray();
  if (arr == nullptr || arr->size() != 2u || !(*arr)[0].isNumber() || !(*arr)[1].isNumber()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Expected [x, y] numeric array"});
  }
  return Vector2d(*(*arr)[0].asNumber(), *(*arr)[1].asNumber());
}

Expected<void, AnimError> ParseJsonKeyTangents(const AnimJsonValue& obj, double scale,
                                               CurveKey& key) {
  if (const AnimJsonValue* inSlope = obj.find("inSlope"); inSlope != nullptr) {
    auto s = ParseJsonSlopeField(*inSlope, scale);
    if (!s.has_value()) {
      return Unexpected(s.error());
    }
    key.inSlope = *s;
  }
  if (const AnimJsonValue* outSlope = obj.find("outSlope"); outSlope != nullptr) {
    auto s = ParseJsonSlopeField(*outSlope, scale);
    if (!s.has_value()) {
      return Unexpected(s.error());
    }
    key.outSlope = *s;
  }
  if (const AnimJsonValue* ob = obj.find("outBezier"); ob != nullptr) {
    auto pt = ParseJsonVec2Array(*ob);
    if (!pt.has_value()) {
      return Unexpected(pt.error());
    }
    key.outBezier = *pt;
  }
  if (const AnimJsonValue* ib = obj.find("inBezier"); ib != nullptr) {
    auto pt = ParseJsonVec2Array(*ib);
    if (!pt.has_value()) {
      return Unexpected(pt.error());
    }
    key.inBezier = *pt;
  }
  return {};
}

Expected<CurveKey, AnimError> ParseJsonCurveKey(const AnimJsonValue& obj, double scale) {
  const AnimJsonValue* timeVal = obj.find("time");
  const AnimJsonValue* valueVal = obj.find("value");
  if (!obj.isObject() || timeVal == nullptr || !timeVal->isNumber() || valueVal == nullptr ||
      !valueVal->isNumber() || *timeVal->asNumber() < 0.0) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue,
                                "JSON curve key requires non-negative time and numeric value"});
  }
  CurveKey key{.time = *timeVal->asNumber(), .value = *valueVal->asNumber() * scale};
  if (const AnimJsonValue* interpVal = obj.find("interp"); interpVal != nullptr) {
    const auto interp =
        interpVal->isString() ? ParseInterpolationName(*interpVal->asString()) : std::nullopt;
    if (!interp.has_value()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid curve interpolation mode"});
    }
    key.interpolation = *interp;
  }
  if (auto err = ParseJsonKeyTangents(obj, scale, key); !err.has_value()) {
    return Unexpected(err.error());
  }
  return key;
}

Expected<Curve, AnimError> ParseJsonCurve(const AnimJsonValue& keysVal, double scale,
                                          const AnimLimits& limits) {
  const auto* arr = keysVal.asArray();
  if (arr == nullptr) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "keys must be a JSON array"});
  }
  if (arr->size() > limits.maxKeysPerTrack) {
    return Unexpected(
        AnimError{AnimErrorCode::LimitExceeded, "JSON track key count exceeds limit"});
  }
  std::vector<CurveKey> keys;
  keys.reserve(arr->size());
  for (const AnimJsonValue& item : *arr) {
    auto key = ParseJsonCurveKey(item, scale);
    if (!key.has_value()) {
      return Unexpected(key.error());
    }
    keys.push_back(*key);
  }
  return Curve(std::move(keys));
}

TransformTrack& FindOrCreateTransformTrack(Clip& clip, std::string_view target) {
  for (TransformTrack& track : clip.transformTracks) {
    if (track.target == target) {
      return track;
    }
  }
  clip.transformTracks.push_back(TransformTrack{.target = std::string(target)});
  return clip.transformTracks.back();
}

Curve* SelectTransformChannel(TransformTrack& track, std::string_view channel) {
  if (channel == "posX" || channel == "x") {
    return &track.posX;
  }
  if (channel == "posY" || channel == "y") {
    return &track.posY;
  }
  if (channel == "rotation") {
    return &track.rotation;
  }
  if (channel == "scaleX") {
    return &track.scaleX;
  }
  if (channel == "scaleY") {
    return &track.scaleY;
  }
  return nullptr;
}

Expected<void, AnimError> ParseJsonTransformTrack(const AnimJsonValue& obj, std::string_view target,
                                                  const AnimJsonValue& keysVal,
                                                  const AnimLimits& limits, Clip& clip) {
  const AnimJsonValue* channelVal = obj.find("channel");
  if (channelVal == nullptr || !channelVal->isString()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "Transform track requires string 'channel'"});
  }
  const std::string& channel = *channelVal->asString();
  const AnimJsonValue* unitsVal = obj.find("units");
  const double scale = (channel == "rotation" && unitsVal != nullptr && unitsVal->isString() &&
                        *unitsVal->asString() == "deg")
                           ? kDegreesToRadians
                           : 1.0;
  auto curve = ParseJsonCurve(keysVal, scale, limits);
  if (!curve.has_value()) {
    return Unexpected(curve.error());
  }
  TransformTrack& track = FindOrCreateTransformTrack(clip, target);
  Curve* dst = SelectTransformChannel(track, channel);
  if (dst == nullptr) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Unknown transform channel '" + channel + "'"});
  }
  *dst = std::move(*curve);
  return {};
}

std::optional<double> JsonNumberField(const AnimJsonValue& obj, std::string_view key) {
  const AnimJsonValue* val = obj.find(key);
  if (val == nullptr || !val->isNumber()) {
    return std::nullopt;
  }
  return *val->asNumber();
}

Expected<void, AnimError> AppendJsonColorKey(const AnimJsonValue& item, ColorTrack& track) {
  const auto t = JsonNumberField(item, "time");
  const auto r = JsonNumberField(item, "r");
  const auto g = JsonNumberField(item, "g");
  const auto b = JsonNumberField(item, "b");
  if (!t || *t < 0.0 || !r || !g || !b) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Color key requires time, r, g, b"});
  }
  const double alpha = JsonNumberField(item, "a").value_or(1.0);
  track.r.addKey(CurveKey{.time = *t, .value = *r});
  track.g.addKey(CurveKey{.time = *t, .value = *g});
  track.b.addKey(CurveKey{.time = *t, .value = *b});
  track.a.addKey(CurveKey{.time = *t, .value = alpha});
  return {};
}

Expected<void, AnimError> ParseJsonColorTrack(const AnimJsonValue& obj, std::string_view target,
                                              const AnimJsonValue& keysVal,
                                              const AnimLimits& limits, Clip& clip) {
  const auto* arr = keysVal.asArray();
  if (arr == nullptr || arr->size() > limits.maxKeysPerTrack) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid color track keys"});
  }
  ColorTrack track{.target = std::string(target)};
  if (const AnimJsonValue* prop = obj.find("property"); prop != nullptr && prop->isString()) {
    track.property = *prop->asString();
  }
  for (const AnimJsonValue& item : *arr) {
    if (auto err = AppendJsonColorKey(item, track); !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  clip.colorTracks.push_back(std::move(track));
  return {};
}

Expected<void, AnimError> ParseJsonVisibilityTrack(std::string_view target,
                                                   const AnimJsonValue::Array& arr, Clip& clip) {
  VisibilityTrack track{.target = std::string(target)};
  for (const AnimJsonValue& item : arr) {
    const AnimJsonValue* t = item.find("time");
    const AnimJsonValue* v = item.find("visible");
    if (t == nullptr || !t->isNumber() || *t->asNumber() < 0.0 || v == nullptr || !v->isBool()) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Visibility key requires time and bool visible"});
    }
    track.keys.push_back(VisibilityKey{*t->asNumber(), *v->asBool()});
  }
  clip.visibilityTracks.push_back(std::move(track));
  return {};
}

Expected<void, AnimError> ParseJsonSpriteTrack(std::string_view target,
                                               const AnimJsonValue::Array& arr, Clip& clip) {
  SpriteTrack track{.target = std::string(target)};
  for (const AnimJsonValue& item : arr) {
    const AnimJsonValue* t = item.find("time");
    const AnimJsonValue* s = item.find("sprite");
    if (t == nullptr || !t->isNumber() || *t->asNumber() < 0.0 || s == nullptr || !s->isString()) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Sprite key requires time and string sprite"});
    }
    track.keys.push_back(SpriteKey{*t->asNumber(), *s->asString()});
  }
  clip.spriteTracks.push_back(std::move(track));
  return {};
}

Expected<void, AnimError> ParseJsonDrawOrderTrack(const AnimJsonValue::Array& arr,
                                                  const AnimLimits& limits, Clip& clip) {
  for (const AnimJsonValue& item : arr) {
    const AnimJsonValue* t = item.find("time");
    const AnimJsonValue* order = item.find("order");
    if (t == nullptr || !t->isNumber() || *t->asNumber() < 0.0 || order == nullptr ||
        !order->isArray() || order->asArray()->size() > limits.maxDrawOrderElements) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "DrawOrder key requires time and order array"});
    }
    DrawOrderKey key{.time = *t->asNumber()};
    for (const AnimJsonValue& elem : *order->asArray()) {
      if (!elem.isString()) {
        return Unexpected(AnimError{AnimErrorCode::InvalidValue, "DrawOrder entry must be string"});
      }
      key.elementIds.push_back(*elem.asString());
    }
    clip.drawOrderKeys.push_back(std::move(key));
  }
  return {};
}

Expected<void, AnimError> ParseJsonScalarTrack(const AnimJsonValue& obj, std::string_view type,
                                               std::string_view target,
                                               const AnimJsonValue& keysVal,
                                               const AnimLimits& limits, Clip& clip) {
  auto curve = ParseJsonCurve(keysVal, 1.0, limits);
  if (!curve.has_value()) {
    return Unexpected(curve.error());
  }
  FloatTrack track{.target = std::string(target), .curve = std::move(*curve)};
  if (const AnimJsonValue* prop = obj.find("property"); prop != nullptr && prop->isString()) {
    track.property = *prop->asString();
  }
  if (type == "opacity") {
    clip.opacityTracks.push_back(std::move(track));
  } else {
    clip.numberTracks.push_back(std::move(track));
  }
  return {};
}

Expected<void, AnimError> ParseJsonTargetedTrack(const AnimJsonValue& obj, std::string_view type,
                                                 std::string_view target,
                                                 const AnimJsonValue& keysVal,
                                                 const AnimLimits& limits, Clip& clip) {
  if (type == "transform") {
    return ParseJsonTransformTrack(obj, target, keysVal, limits, clip);
  }
  if (type == "opacity" || type == "number") {
    return ParseJsonScalarTrack(obj, type, target, keysVal, limits, clip);
  }
  if (type == "color") {
    return ParseJsonColorTrack(obj, target, keysVal, limits, clip);
  }
  const auto* arr = keysVal.asArray();
  if (arr == nullptr || arr->size() > limits.maxKeysPerTrack) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid discrete track keys"});
  }
  if (type == "visibility") {
    return ParseJsonVisibilityTrack(target, *arr, clip);
  }
  if (type == "sprite") {
    return ParseJsonSpriteTrack(target, *arr, clip);
  }
  return Unexpected(AnimError{AnimErrorCode::InvalidValue,
                              "Unsupported JSON track type '" + std::string(type) + "'"});
}

Expected<void, AnimError> ParseJsonTrack(const AnimJsonValue& obj, const AnimLimits& limits,
                                         Clip& clip) {
  const AnimJsonValue* typeVal = obj.find("type");
  const AnimJsonValue* keysVal = obj.find("keys");
  if (typeVal == nullptr || !typeVal->isString() || keysVal == nullptr) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "JSON track requires 'type' and 'keys'"});
  }
  const std::string& type = *typeVal->asString();
  if (type == "drawOrder") {
    const auto* arr = keysVal->asArray();
    if (arr == nullptr || arr->size() > limits.maxKeysPerTrack) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Invalid drawOrder keys"});
    }
    return ParseJsonDrawOrderTrack(*arr, limits, clip);
  }
  const AnimJsonValue* targetVal = obj.find("target");
  if (targetVal == nullptr || !targetVal->isString() || targetVal->asString()->empty()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "JSON track requires non-empty 'target'"});
  }
  return ParseJsonTargetedTrack(obj, type, *targetVal->asString(), *keysVal, limits, clip);
}

Expected<ClipEvent, AnimError> ParseSingleJsonEvent(const AnimJsonValue& item) {
  const AnimJsonValue* name = item.find("name");
  const auto time = JsonNumberField(item, "time");
  if (name == nullptr || !name->isString() || name->asString()->empty() || !time || *time < 0.0) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Event requires non-empty name and time >= 0"});
  }
  const AnimJsonValue* payload = item.find("payload");
  return ClipEvent{
      .name = *name->asString(),
      .time = *time,
      .point = Vector2d(JsonNumberField(item, "x").value_or(0.0),
                        JsonNumberField(item, "y").value_or(0.0)),
      .payload = payload != nullptr && payload->isString() ? *payload->asString() : std::string{},
  };
}

Expected<void, AnimError> ParseJsonEvents(const AnimJsonValue& eventsVal, const AnimLimits& limits,
                                          Clip& clip) {
  const auto* arr = eventsVal.asArray();
  if (arr == nullptr) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "events must be an array"});
  }
  if (arr->size() > limits.maxEventsPerClip) {
    return Unexpected(AnimError{AnimErrorCode::LimitExceeded, "Event count exceeds limit"});
  }
  for (const AnimJsonValue& item : *arr) {
    auto ev = ParseSingleJsonEvent(item);
    if (!ev.has_value()) {
      return Unexpected(ev.error());
    }
    clip.events.push_back(std::move(*ev));
  }
  return {};
}

Expected<void, AnimError> ValidateJsonVersion(const AnimJsonValue& obj, bool required) {
  const AnimJsonValue* ver = obj.find("version");
  if (ver == nullptr) {
    if (required) {
      return Unexpected(AnimError{AnimErrorCode::UnsupportedVersion, "Missing clip JSON version"});
    }
    return {};
  }
  if (!ver->isNumber() || *ver->asNumber() != static_cast<double>(kAnimFormatVersion)) {
    return Unexpected(
        AnimError{AnimErrorCode::UnsupportedVersion, "Unsupported clip JSON version"});
  }
  return {};
}

Expected<void, AnimError> ParseJsonClipMetadata(const AnimJsonValue& obj, Clip& clip) {
  const AnimJsonValue* nameVal = obj.find("name");
  if (nameVal == nullptr || !nameVal->isString() || nameVal->asString()->empty()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "Clip JSON requires non-empty 'name'"});
  }
  clip.name = *nameVal->asString();
  if (const AnimJsonValue* dur = obj.find("duration"); dur != nullptr) {
    if (!dur->isNumber() || *dur->asNumber() < 0.0) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Clip duration must be >= 0"});
    }
    clip.duration = *dur->asNumber();
  }
  if (const AnimJsonValue* loop = obj.find("loop"); loop != nullptr) {
    if (!loop->isBool()) {
      return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Clip loop must be boolean"});
    }
    clip.loop = *loop->asBool();
  }
  return {};
}

Expected<Clip, AnimError> ParseClipFromJsonValue(const AnimJsonValue& obj, const AnimLimits& limits,
                                                 bool requireVersion) {
  if (!obj.isObject()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Clip must be a JSON object"});
  }
  if (auto verErr = ValidateJsonVersion(obj, requireVersion); !verErr.has_value()) {
    return Unexpected(verErr.error());
  }
  Clip clip;
  if (auto metaErr = ParseJsonClipMetadata(obj, clip); !metaErr.has_value()) {
    return Unexpected(metaErr.error());
  }
  if (const AnimJsonValue* tracks = obj.find("tracks"); tracks != nullptr) {
    const auto* arr = tracks->asArray();
    if (arr == nullptr || arr->size() > limits.maxTracksPerClip) {
      return Unexpected(
          AnimError{AnimErrorCode::LimitExceeded, "Track list invalid or exceeds limit"});
    }
    for (const AnimJsonValue& tr : *arr) {
      if (auto err = ParseJsonTrack(tr, limits, clip); !err.has_value()) {
        return Unexpected(err.error());
      }
    }
  }
  if (const AnimJsonValue* events = obj.find("events"); events != nullptr) {
    if (auto err = ParseJsonEvents(*events, limits, clip); !err.has_value()) {
      return Unexpected(err.error());
    }
  }
  clip.sortDiscreteData();
  return clip;
}

void WriteJsonEscaped(std::ostringstream& os, std::string_view text) {
  os << '"';
  for (char c : text) {
    if (c == '"' || c == '\\') {
      os << '\\' << c;
    } else if (c == '\n') {
      os << "\\n";
    } else if (c == '\t') {
      os << "\\t";
    } else {
      os << c;
    }
  }
  os << '"';
}

void WriteCurveKeysJson(std::ostringstream& os, const Curve& curve) {
  os << '[';
  const auto keys = curve.keys();
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (i > 0u) {
      os << ',';
    }
    const CurveKey& k = keys[i];
    os << "{\"time\":" << k.time << ",\"value\":" << k.value << ",\"interp\":\""
       << InterpolationToString(k.interpolation) << "\"";
    if (k.interpolation == CurveInterpolation::Hermite) {
      os << ",\"inSlope\":";
      if (std::isinf(k.inSlope)) {
        os << "\"step\"";
      } else {
        os << k.inSlope;
      }
      os << ",\"outSlope\":";
      if (std::isinf(k.outSlope)) {
        os << "\"step\"";
      } else {
        os << k.outSlope;
      }
    } else if (k.interpolation == CurveInterpolation::Bezier) {
      os << ",\"outBezier\":[" << k.outBezier.x << ',' << k.outBezier.y << "],\"inBezier\":["
         << k.inBezier.x << ',' << k.inBezier.y << ']';
    }
    os << '}';
  }
  os << ']';
}

void WriteTransformChannelTrack(std::ostringstream& os, std::string_view target,
                                std::string_view channel, const Curve& curve, bool& firstTrack) {
  if (curve.empty()) {
    return;
  }
  if (!firstTrack) {
    os << ',';
  }
  firstTrack = false;
  os << "{\"type\":\"transform\",\"target\":";
  WriteJsonEscaped(os, target);
  os << ",\"channel\":\"" << channel << "\",\"keys\":";
  WriteCurveKeysJson(os, curve);
  os << '}';
}

void WriteColorAndDrawOrderTracksJson(std::ostringstream& os, const Clip& clip, bool& firstTrack) {
  auto comma = [&]() {
    if (!firstTrack) {
      os << ',';
    }
    firstTrack = false;
  };
  for (const ColorTrack& t : clip.colorTracks) {
    comma();
    os << "{\"type\":\"color\",\"target\":";
    WriteJsonEscaped(os, t.target);
    os << ",\"property\":";
    WriteJsonEscaped(os, t.property);
    os << ",\"keys\":[";
    const auto rKeys = t.r.keys();
    for (std::size_t i = 0; i < rKeys.size(); ++i) {
      if (i > 0u) {
        os << ',';
      }
      const double time = rKeys[i].time;
      os << "{\"time\":" << time << ",\"r\":" << t.r.evaluate(time)
         << ",\"g\":" << t.g.evaluate(time) << ",\"b\":" << t.b.evaluate(time)
         << ",\"a\":" << (t.a.empty() ? 1.0 : t.a.evaluate(time)) << '}';
    }
    os << "]}";
  }
  if (!clip.drawOrderKeys.empty()) {
    comma();
    os << "{\"type\":\"drawOrder\",\"keys\":[";
    for (std::size_t i = 0; i < clip.drawOrderKeys.size(); ++i) {
      if (i > 0u) {
        os << ',';
      }
      os << "{\"time\":" << clip.drawOrderKeys[i].time << ",\"order\":[";
      for (std::size_t j = 0; j < clip.drawOrderKeys[i].elementIds.size(); ++j) {
        if (j > 0u) {
          os << ',';
        }
        WriteJsonEscaped(os, clip.drawOrderKeys[i].elementIds[j]);
      }
      os << "]}";
    }
    os << "]}";
  }
}

void WriteScalarAndDiscreteTracksJson(std::ostringstream& os, const Clip& clip, bool& firstTrack) {
  auto comma = [&]() {
    if (!firstTrack) {
      os << ',';
    }
    firstTrack = false;
  };
  for (const FloatTrack& t : clip.opacityTracks) {
    comma();
    os << "{\"type\":\"opacity\",\"target\":";
    WriteJsonEscaped(os, t.target);
    os << ",\"keys\":";
    WriteCurveKeysJson(os, t.curve);
    os << '}';
  }
  for (const FloatTrack& t : clip.numberTracks) {
    comma();
    os << "{\"type\":\"number\",\"target\":";
    WriteJsonEscaped(os, t.target);
    os << ",\"property\":";
    WriteJsonEscaped(os, t.property);
    os << ",\"keys\":";
    WriteCurveKeysJson(os, t.curve);
    os << '}';
  }
  for (const VisibilityTrack& t : clip.visibilityTracks) {
    comma();
    os << "{\"type\":\"visibility\",\"target\":";
    WriteJsonEscaped(os, t.target);
    os << ",\"keys\":[";
    for (std::size_t i = 0; i < t.keys.size(); ++i) {
      if (i > 0u) {
        os << ',';
      }
      os << "{\"time\":" << t.keys[i].time
         << ",\"visible\":" << (t.keys[i].visible ? "true" : "false") << '}';
    }
    os << "]}";
  }
  for (const SpriteTrack& t : clip.spriteTracks) {
    comma();
    os << "{\"type\":\"sprite\",\"target\":";
    WriteJsonEscaped(os, t.target);
    os << ",\"keys\":[";
    for (std::size_t i = 0; i < t.keys.size(); ++i) {
      if (i > 0u) {
        os << ',';
      }
      os << "{\"time\":" << t.keys[i].time << ",\"sprite\":";
      WriteJsonEscaped(os, t.keys[i].spriteId);
      os << '}';
    }
    os << "]}";
  }
}

}  // namespace

const Clip* LoadedRig::findClip(std::string_view name) const {
  const auto it = clips.find(name);
  return it == clips.end() ? nullptr : &it->second;
}

Expected<LoadedRig, AnimError> LoadRigFromSvg(std::string_view svgSource,
                                              const AnimLimits& limits) {
  if (svgSource.size() > limits.maxInputBytes) {
    return Unexpected(AnimError{AnimErrorCode::InputTooLarge, "SVG rig exceeds maxInputBytes"});
  }
  svg::parser::SVGParser::Options options;
  options.maximumInputSize = limits.maxInputBytes;
  ParseWarningSink warningSink;
  auto parsed = svg::parser::SVGParser::ParseSVG(svgSource, warningSink, options);
  if (parsed.hasError()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidSyntax,
                                std::string(std::string_view(parsed.error().reason))});
  }

  LoadedRig loaded;
  loaded.document = std::move(parsed.result());
  const std::optional<svg::SVGElement> rigElem = FindRigElement(loaded.document.svgElement());
  if (!rigElem.has_value()) {
    return Unexpected(
        AnimError{AnimErrorCode::MissingField, "SVG contains no urn:donner:anim:1 rig element"});
  }

  const auto version = ParseStrictFiniteDouble(PlainAttr(*rigElem, "version").value_or(""));
  if (!version.has_value() || *version != static_cast<double>(kAnimFormatVersion)) {
    return Unexpected(AnimError{AnimErrorCode::UnsupportedVersion,
                                "anim:rig version must be " + std::to_string(kAnimFormatVersion)});
  }

  if (auto err = ParseRigChildren(*rigElem, limits, loaded); !err.has_value()) {
    return Unexpected(err.error());
  }

  std::size_t totalSkinnedPoints = 0;
  if (auto err = CollectElementBindings(loaded.document.svgElement(), limits, totalSkinnedPoints,
                                        loaded.skeleton);
      !err.has_value()) {
    return Unexpected(err.error());
  }

  loaded.skeleton.bindDocument(loaded.document);
  return loaded;
}

Expected<Clip, AnimError> ParseClipFromJson(std::string_view jsonSource, const AnimLimits& limits) {
  auto parsed = ParseAnimJson(jsonSource, limits);
  if (!parsed.has_value()) {
    return Unexpected(parsed.error());
  }
  return ParseClipFromJsonValue(*parsed, limits, /*requireVersion=*/true);
}

Expected<std::map<std::string, Clip, std::less<>>, AnimError> ParseClipLibraryFromJson(
    std::string_view jsonSource, const AnimLimits& limits) {
  auto parsed = ParseAnimJson(jsonSource, limits);
  if (!parsed.has_value()) {
    return Unexpected(parsed.error());
  }
  if (!parsed->isObject()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Clip library JSON must be an object"});
  }
  if (auto verErr = ValidateJsonVersion(*parsed, /*required=*/true); !verErr.has_value()) {
    return Unexpected(verErr.error());
  }

  std::map<std::string, Clip, std::less<>> out;
  const AnimJsonValue* clipsVal = parsed->find("clips");
  if (clipsVal == nullptr) {
    auto single = ParseClipFromJsonValue(*parsed, limits, /*requireVersion=*/true);
    if (!single.has_value()) {
      return Unexpected(single.error());
    }
    out.emplace(single->name, std::move(*single));
    return out;
  }
  const auto* arr = clipsVal->asArray();
  if (arr == nullptr || arr->size() > limits.maxClips) {
    return Unexpected(
        AnimError{AnimErrorCode::LimitExceeded, "Clip library array invalid or exceeds limit"});
  }
  for (const AnimJsonValue& item : *arr) {
    auto clip = ParseClipFromJsonValue(item, limits, /*requireVersion=*/false);
    if (!clip.has_value()) {
      return Unexpected(clip.error());
    }
    if (!out.emplace(clip->name, std::move(*clip)).second) {
      return Unexpected(
          AnimError{AnimErrorCode::DuplicateId, "Duplicate clip name in JSON library"});
    }
  }
  return out;
}

std::string SerializeClipToJson(const Clip& clip) {
  std::ostringstream os;
  os << std::setprecision(12);
  os << "{\"version\":" << kAnimFormatVersion << ",\"name\":";
  WriteJsonEscaped(os, clip.name);
  os << ",\"duration\":" << clip.duration << ",\"loop\":" << (clip.loop ? "true" : "false")
     << ",\"tracks\":[";
  bool firstTrack = true;
  for (const TransformTrack& t : clip.transformTracks) {
    WriteTransformChannelTrack(os, t.target, "posX", t.posX, firstTrack);
    WriteTransformChannelTrack(os, t.target, "posY", t.posY, firstTrack);
    WriteTransformChannelTrack(os, t.target, "rotation", t.rotation, firstTrack);
    WriteTransformChannelTrack(os, t.target, "scaleX", t.scaleX, firstTrack);
    WriteTransformChannelTrack(os, t.target, "scaleY", t.scaleY, firstTrack);
  }
  WriteScalarAndDiscreteTracksJson(os, clip, firstTrack);
  WriteColorAndDrawOrderTracksJson(os, clip, firstTrack);
  os << "],\"events\":[";
  for (std::size_t i = 0; i < clip.events.size(); ++i) {
    if (i > 0u) {
      os << ',';
    }
    const ClipEvent& ev = clip.events[i];
    os << "{\"name\":";
    WriteJsonEscaped(os, ev.name);
    os << ",\"time\":" << ev.time << ",\"x\":" << ev.point.x << ",\"y\":" << ev.point.y
       << ",\"payload\":";
    WriteJsonEscaped(os, ev.payload);
    os << '}';
  }
  os << "]}";
  return os.str();
}

}  // namespace donner::engine
