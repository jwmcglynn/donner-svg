#include "donner/engine/anim/Skeleton2D.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

#include "donner/base/MathUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGPathElement.h"

namespace donner::engine {
namespace {

constexpr double kEpsilon = 1e-9;
constexpr double kMaxSpringSubstep = 1.0 / 120.0;
constexpr int kMaxSpringSubsteps = 16;

double WrapAngleRadians(double angle) {
  constexpr double kTwoPi = 2.0 * MathConstants<double>::kPi;
  return std::remainder(angle, kTwoPi);
}

double ClampRotation(const Bone& bone, double angle) {
  return std::clamp(angle, bone.minRotationRadians, bone.maxRotationRadians);
}

double WorldRotationOf(const Transform2d& rigFromBone) {
  return std::atan2(rigFromBone.data[1], rigFromBone.data[0]);
}

Transform2d SafeInverse(const Transform2d& transform) {
  const double det = transform.determinant();
  if (!std::isfinite(det) || std::abs(det) < 1e-12) {
    return Transform2d();
  }
  return transform.inverse();
}

Transform2d ParentFromBoneMatrix(const Vector2d& position, double rotationRadians,
                                 const Vector2d& scale) {
  return Transform2d::Scale(scale) * Transform2d::Rotate(rotationRadians) *
         Transform2d::Translate(position);
}

BoneWorldPose MakeWorldPose(const Transform2d& rigFromBone, double length) {
  BoneWorldPose pose;
  pose.rigFromBone = rigFromBone;
  pose.boneFromRig = SafeInverse(rigFromBone);
  pose.headPosition = rigFromBone.transformPosition(Vector2d::Zero());
  pose.tipPosition = rigFromBone.transformPosition(Vector2d(length, 0.0));
  return pose;
}

double DistancePointToSegment(const Vector2d& p, const Vector2d& a, const Vector2d& b) {
  const Vector2d ab = b - a;
  const double lenSq = ab.lengthSquared();
  if (lenSq <= 1e-12) {
    return p.distance(a);
  }
  const double t = std::clamp(((p - a).dot(ab)) / lenSq, 0.0, 1.0);
  const Vector2d closest = a + ab * t;
  return p.distance(closest);
}

void CollectElementsById(const svg::SVGElement& element,
                         std::map<std::string, svg::SVGElement, std::less<>>& index) {
  const RcString id = element.id();
  if (!id.empty()) {
    index.emplace(std::string(std::string_view(id)), element);
  }
  for (std::optional<svg::SVGElement> child = element.firstChild(); child.has_value();
       child = child->nextSibling()) {
    CollectElementsById(*child, index);
  }
}

Path BuildNormalizedPath(const svg::SVGPathElement& pathElement) {
  const std::vector<svg::SVGPathSegment> segments =
      pathElement.getPathData(svg::SVGPathDataOptions{.normalize = true});
  PathBuilder builder;
  for (const svg::SVGPathSegment& seg : segments) {
    if (seg.type == 'M' && seg.values.size() >= 2u) {
      builder.moveTo({seg.values[0], seg.values[1]});
    } else if (seg.type == 'L' && seg.values.size() >= 2u) {
      builder.lineTo({seg.values[0], seg.values[1]});
    } else if (seg.type == 'C' && seg.values.size() >= 6u) {
      builder.curveTo({seg.values[0], seg.values[1]}, {seg.values[2], seg.values[3]},
                      {seg.values[4], seg.values[5]});
    } else if (seg.type == 'Z') {
      builder.closePath();
    }
  }
  return builder.build();
}

bool AreHandlesCollinearOpposite(const Vector2d& inHandle, const Vector2d& anchor,
                                 const Vector2d& outHandle) {
  const Vector2d vIn = anchor - inHandle;
  const Vector2d vOut = outHandle - anchor;
  const double lenIn = vIn.length();
  const double lenOut = vOut.length();
  if (lenIn < 1e-6 || lenOut < 1e-6) {
    return false;
  }
  const double cosAngle = (vIn / lenIn).dot(vOut / lenOut);
  return cosAngle > 0.995;
}

void MaybeAddClosedSubpathJoint(std::span<const Path::Command> commands,
                                std::span<const Vector2d> points, std::size_t closeCmdIdx,
                                std::optional<std::size_t> subpathMovePoint,
                                std::optional<std::size_t> subpathFirstCurveCmd,
                                std::vector<SmoothCubicJoint>& joints) {
  if (closeCmdIdx == 0u || commands[closeCmdIdx - 1u].verb != Path::Verb::CurveTo ||
      !subpathMovePoint.has_value() || !subpathFirstCurveCmd.has_value()) {
    return;
  }
  const Path::Command& lastCurve = commands[closeCmdIdx - 1u];
  const Path::Command& firstCurve = commands[*subpathFirstCurveCmd];
  const std::size_t inIdx = lastCurve.pointIndex + 1u;
  const std::size_t anchorIdx = lastCurve.pointIndex + 2u;
  const std::size_t outIdx = firstCurve.pointIndex;
  if (points[anchorIdx].distance(points[*subpathMovePoint]) < 1e-4 &&
      AreHandlesCollinearOpposite(points[inIdx], points[anchorIdx], points[outIdx])) {
    joints.push_back(SmoothCubicJoint{inIdx, anchorIdx, outIdx});
  }
}

std::vector<SmoothCubicJoint> DetectSmoothCubicJoints(const Path& path) {
  std::vector<SmoothCubicJoint> joints;
  const auto commands = path.commands();
  const auto points = path.points();
  std::optional<std::size_t> subpathMovePoint;
  std::optional<std::size_t> subpathFirstCurveCmd;

  for (std::size_t i = 0; i < commands.size(); ++i) {
    const Path::Command& cmd = commands[i];
    if (cmd.verb == Path::Verb::MoveTo) {
      subpathMovePoint = cmd.pointIndex;
      subpathFirstCurveCmd = std::nullopt;
    } else if (cmd.verb == Path::Verb::CurveTo) {
      if (!subpathFirstCurveCmd.has_value()) {
        subpathFirstCurveCmd = i;
      }
      if (i + 1u < commands.size() && commands[i + 1u].verb == Path::Verb::CurveTo) {
        const std::size_t inIdx = cmd.pointIndex + 1u;
        const std::size_t anchorIdx = cmd.pointIndex + 2u;
        const std::size_t outIdx = commands[i + 1u].pointIndex;
        if (AreHandlesCollinearOpposite(points[inIdx], points[anchorIdx], points[outIdx])) {
          joints.push_back(SmoothCubicJoint{inIdx, anchorIdx, outIdx});
        }
      }
    } else if (cmd.verb == Path::Verb::ClosePath) {
      MaybeAddClosedSubpathJoint(commands, points, i, subpathMovePoint, subpathFirstCurveCmd,
                                 joints);
    }
  }
  return joints;
}

void ApplySmoothJointProjection(std::span<const SmoothCubicJoint> joints,
                                std::vector<Vector2d>& points) {
  for (const SmoothCubicJoint& joint : joints) {
    if (joint.inHandleIndex >= points.size() || joint.anchorIndex >= points.size() ||
        joint.outHandleIndex >= points.size()) {
      continue;
    }
    const Vector2d anchor = points[joint.anchorIndex];
    const Vector2d vIn = anchor - points[joint.inHandleIndex];
    const Vector2d vOut = points[joint.outHandleIndex] - anchor;
    const double lenIn = vIn.length();
    const double lenOut = vOut.length();
    if (lenIn < 1e-6 || lenOut < 1e-6) {
      continue;
    }
    const Vector2d tangentSum = (vIn / lenIn) + (vOut / lenOut);
    const double tangentLen = tangentSum.length();
    if (tangentLen < 1e-6) {
      continue;
    }
    const Vector2d unitTangent = tangentSum / tangentLen;
    points[joint.inHandleIndex] = anchor - unitTangent * lenIn;
    points[joint.outHandleIndex] = anchor + unitTangent * lenOut;
  }
}

Path RebuildPathWithPoints(const Path& restPath, const std::vector<Vector2d>& newPoints) {
  PathBuilder builder;
  for (const Path::Command& cmd : restPath.commands()) {
    const std::size_t idx = cmd.pointIndex;
    switch (cmd.verb) {
      case Path::Verb::MoveTo: builder.moveTo(newPoints[idx]); break;
      case Path::Verb::LineTo: builder.lineTo(newPoints[idx]); break;
      case Path::Verb::QuadTo: builder.quadTo(newPoints[idx], newPoints[idx + 1u]); break;
      case Path::Verb::CurveTo:
        builder.curveTo(newPoints[idx], newPoints[idx + 1u], newPoints[idx + 2u]);
        break;
      case Path::Verb::ClosePath: builder.closePath(); break;
    }
  }
  return builder.build();
}

void ApplyElementDisplay(svg::SVGElement& element, bool visible) {
  if (visible) {
    element.removeAttribute(xml::XMLQualifiedNameRef("display"));
  } else {
    (void)element.setAttribute(xml::XMLQualifiedNameRef("display"), "none");
  }
}

void ApplyDrawOrderToDom(std::span<const std::string> drawOrder,
                         const std::map<std::string, svg::SVGElement, std::less<>>& byId) {
  for (const std::string& id : drawOrder) {
    const auto it = byId.find(id);
    if (it == byId.end()) {
      continue;
    }
    std::optional<svg::SVGElement> parent = it->second.parentElement();
    if (parent.has_value()) {
      (void)parent->appendChild(it->second);
    }
  }
}

void ApplyColorVariablesToDom(const std::map<std::string, std::string, std::less<>>& variables,
                              std::span<const ColorVariableBinding> bindings,
                              svg::SVGDocument& document,
                              const std::map<std::string, svg::SVGElement, std::less<>>& byId) {
  std::ostringstream cssVars;
  bool hasCustomProp = false;
  for (const auto& [name, value] : variables) {
    if (name.starts_with("--")) {
      cssVars << name << ":" << value << ";";
      hasCustomProp = true;
    }
  }
  if (hasCustomProp) {
    document.svgElement().updateStyle(cssVars.str());
  }
  for (const ColorVariableBinding& binding : bindings) {
    const auto varIt = variables.find(binding.variableName);
    const auto elemIt = byId.find(binding.elementId);
    if (varIt == variables.end() || elemIt == byId.end()) {
      continue;
    }
    svg::SVGElement elem = elemIt->second;
    (void)elem.setAttribute(xml::XMLQualifiedNameRef(binding.attribute), varIt->second);
  }
}

void ApplySlotsToDom(std::span<const Slot> slots,
                     const std::map<std::string, svg::SVGElement, std::less<>>& byId) {
  for (const Slot& slot : slots) {
    for (const std::string& optionId : slot.optionElementIds) {
      const auto it = byId.find(optionId);
      if (it == byId.end()) {
        continue;
      }
      svg::SVGElement elem = it->second;
      ApplyElementDisplay(elem, optionId == slot.activeElementId);
    }
  }
}

void ApplyOverridesToDom(const std::map<std::string, double, std::less<>>& opacities,
                         const std::map<std::string, bool, std::less<>>& visibilities,
                         const std::map<std::string, svg::SVGElement, std::less<>>& byId) {
  for (const auto& [id, opacity] : opacities) {
    const auto it = byId.find(id);
    if (it == byId.end()) {
      continue;
    }
    svg::SVGElement elem = it->second;
    (void)elem.setAttribute(xml::XMLQualifiedNameRef("opacity"), std::to_string(opacity));
  }
  for (const auto& [id, visible] : visibilities) {
    const auto it = byId.find(id);
    if (it == byId.end()) {
      continue;
    }
    svg::SVGElement elem = it->second;
    ApplyElementDisplay(elem, visible);
  }
}

double ResolveAutoFalloff(std::span<const Bone> bones, std::span<const int> candidates,
                          double requestedFalloff) {
  if (requestedFalloff > 0.0 && std::isfinite(requestedFalloff)) {
    return requestedFalloff;
  }
  double totalLength = 0.0;
  std::size_t count = 0;
  for (int boneIdx : candidates) {
    if (boneIdx >= 0 && static_cast<std::size_t>(boneIdx) < bones.size() &&
        bones[static_cast<std::size_t>(boneIdx)].length > 0.0) {
      totalLength += bones[static_cast<std::size_t>(boneIdx)].length;
      ++count;
    }
  }
  return count > 0u ? std::max(1.0, totalLength / static_cast<double>(count)) : 20.0;
}

}  // namespace

void VertexInfluence::add(int boneIndex, double weight) {
  if (boneIndex < 0 || !(weight > 0.0) || !std::isfinite(weight)) {
    return;
  }
  if (count < kMaxInfluences) {
    weights[count++] = BoneWeight{boneIndex, weight};
    return;
  }
  std::size_t minIdx = 0;
  for (std::size_t i = 1; i < kMaxInfluences; ++i) {
    if (weights[i].weight < weights[minIdx].weight) {
      minIdx = i;
    }
  }
  if (weight > weights[minIdx].weight) {
    weights[minIdx] = BoneWeight{boneIndex, weight};
  }
}

void VertexInfluence::normalize() {
  double sum = 0.0;
  for (std::uint8_t i = 0; i < count; ++i) {
    sum += weights[i].weight;
  }
  if (sum <= kEpsilon) {
    return;
  }
  for (std::uint8_t i = 0; i < count; ++i) {
    weights[i].weight /= sum;
  }
}

int Skeleton2D::addBone(Bone bone) {
  const int index = static_cast<int>(bones_.size());
  BonePose restPose;
  restPose.position = bone.restPosition;
  restPose.rotationRadians = bone.restRotationRadians;
  restPose.scale = bone.restScale;
  bones_.push_back(std::move(bone));
  poses_.push_back(restPose);
  restWorldPoses_.emplace_back();
  worldPoses_.emplace_back();
  restPosesDirty_ = true;
  return index;
}

int Skeleton2D::findBoneIndex(std::string_view id) const {
  for (std::size_t i = 0; i < bones_.size(); ++i) {
    if (bones_[i].id == id) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

void Skeleton2D::resetToRestPose() {
  for (std::size_t i = 0; i < bones_.size(); ++i) {
    poses_[i].position = bones_[i].restPosition;
    poses_[i].rotationRadians = bones_[i].restRotationRadians;
    poses_[i].scale = bones_[i].restScale;
  }
  elementOpacities_.clear();
  elementVisibilities_.clear();
  resetSprings();
  evaluateWorldPoses();
}

void Skeleton2D::resetSprings() {
  for (SpringState& state : springStates_) {
    state = SpringState{};
  }
}

void Skeleton2D::addRigidBinding(RigidBinding binding) {
  rigidBindings_.push_back(std::move(binding));
}

void Skeleton2D::addSkinnedPathBinding(SkinnedPathBinding binding) {
  skinnedPaths_.push_back(std::move(binding));
}

void Skeleton2D::addSlot(Slot slot) {
  slots_.push_back(std::move(slot));
}

void Skeleton2D::addSlotOption(std::string_view slotName, std::string_view elementId,
                               bool makeDefault) {
  for (Slot& slot : slots_) {
    if (slot.name != slotName) {
      continue;
    }
    if (std::find(slot.optionElementIds.begin(), slot.optionElementIds.end(), elementId) ==
        slot.optionElementIds.end()) {
      slot.optionElementIds.emplace_back(elementId);
    }
    if (makeDefault || slot.activeElementId.empty()) {
      slot.activeElementId = std::string(elementId);
    }
    return;
  }
  Slot slot;
  slot.name = std::string(slotName);
  slot.optionElementIds.emplace_back(elementId);
  slot.activeElementId = std::string(elementId);
  slots_.push_back(std::move(slot));
}

bool Skeleton2D::setSlot(std::string_view slotName, std::string_view activeElementId) {
  for (Slot& slot : slots_) {
    if (slot.name == slotName) {
      slot.activeElementId = std::string(activeElementId);
      return true;
    }
  }
  return false;
}

std::string Skeleton2D::activeSlotOption(std::string_view slotName) const {
  for (const Slot& slot : slots_) {
    if (slot.name == slotName) {
      return slot.activeElementId;
    }
  }
  return {};
}

void Skeleton2D::addColorVariableBinding(ColorVariableBinding binding) {
  colorBindings_.push_back(std::move(binding));
}

void Skeleton2D::setColorVariable(std::string_view variableName, std::string_view colorValue) {
  colorVariables_[std::string(variableName)] = std::string(colorValue);
}

std::string Skeleton2D::colorVariable(std::string_view variableName) const {
  const auto it = colorVariables_.find(variableName);
  return it == colorVariables_.end() ? std::string{} : it->second;
}

void Skeleton2D::setDrawOrder(std::vector<std::string> elementIds) {
  drawOrder_ = std::move(elementIds);
}

void Skeleton2D::addTwoBoneIk(TwoBoneIkConstraint constraint) {
  twoBoneIks_.push_back(std::move(constraint));
}

TwoBoneIkConstraint* Skeleton2D::findTwoBoneIk(std::string_view id) {
  for (TwoBoneIkConstraint& constraint : twoBoneIks_) {
    if (constraint.id == id) {
      return &constraint;
    }
  }
  return nullptr;
}

void Skeleton2D::addLookAt(LookAtConstraint constraint) {
  lookAts_.push_back(std::move(constraint));
}

LookAtConstraint* Skeleton2D::findLookAt(std::string_view id) {
  for (LookAtConstraint& constraint : lookAts_) {
    if (constraint.id == id) {
      return &constraint;
    }
  }
  return nullptr;
}

void Skeleton2D::addSpring(SpringConstraint constraint) {
  springs_.push_back(std::move(constraint));
  springStates_.emplace_back();
}

SpringConstraint* Skeleton2D::findSpring(std::string_view id) {
  for (SpringConstraint& constraint : springs_) {
    if (constraint.id == id) {
      return &constraint;
    }
  }
  return nullptr;
}

void Skeleton2D::computeRestWorldPoses() {
  for (std::size_t i = 0; i < bones_.size(); ++i) {
    const Bone& bone = bones_[i];
    const Transform2d parentFromBone =
        ParentFromBoneMatrix(bone.restPosition, bone.restRotationRadians, bone.restScale);
    Transform2d rigFromBone = parentFromBone;
    if (bone.parentIndex >= 0 && static_cast<std::size_t>(bone.parentIndex) < i) {
      rigFromBone =
          parentFromBone * restWorldPoses_[static_cast<std::size_t>(bone.parentIndex)].rigFromBone;
    }
    restWorldPoses_[i] = MakeWorldPose(rigFromBone, bone.length);
  }
  restPosesDirty_ = false;
}

void Skeleton2D::evaluateFkPoses() {
  for (std::size_t i = 0; i < bones_.size(); ++i) {
    const Bone& bone = bones_[i];
    const BonePose& pose = poses_[i];
    const double clampedRot = ClampRotation(bone, pose.rotationRadians);
    const Transform2d parentFromBone = ParentFromBoneMatrix(pose.position, clampedRot, pose.scale);
    Transform2d rigFromBone = parentFromBone;
    if (bone.parentIndex >= 0 && static_cast<std::size_t>(bone.parentIndex) < i) {
      rigFromBone =
          parentFromBone * worldPoses_[static_cast<std::size_t>(bone.parentIndex)].rigFromBone;
    }
    worldPoses_[i] = MakeWorldPose(rigFromBone, bone.length);
  }
}

void Skeleton2D::updateSubtreeWorldPoses(int rootBoneIndex) {
  if (rootBoneIndex < 0 || static_cast<std::size_t>(rootBoneIndex) >= bones_.size()) {
    return;
  }
  for (std::size_t i = static_cast<std::size_t>(rootBoneIndex); i < bones_.size(); ++i) {
    const Bone& bone = bones_[i];
    const BonePose& pose = poses_[i];
    const double clampedRot = ClampRotation(bone, pose.rotationRadians);
    const Transform2d parentFromBone = ParentFromBoneMatrix(pose.position, clampedRot, pose.scale);
    Transform2d rigFromBone = parentFromBone;
    if (bone.parentIndex >= 0 && static_cast<std::size_t>(bone.parentIndex) < i) {
      rigFromBone =
          parentFromBone * worldPoses_[static_cast<std::size_t>(bone.parentIndex)].rigFromBone;
    }
    worldPoses_[i] = MakeWorldPose(rigFromBone, bone.length);
  }
}

void Skeleton2D::SolveTwoBoneIk(const Vector2d& rootPos, double parentWorldAngle,
                                double upperLength, double lowerLength, const Vector2d& targetPos,
                                int bendDirection, double& outUpperLocalAngle,
                                double& outLowerLocalAngle) {
  const Vector2d toTarget = targetPos - rootPos;
  const double dist = toTarget.length();
  const double minReach = std::abs(upperLength - lowerLength) + 1e-6;
  const double maxReach = upperLength + lowerLength;
  const double reach = std::clamp(dist, minReach, maxReach);
  const double targetAngle =
      dist > kEpsilon ? std::atan2(toTarget.y, toTarget.x) : parentWorldAngle;
  const double bendSign = bendDirection < 0 ? -1.0 : 1.0;

  const double cosShoulder =
      std::clamp((reach * reach + upperLength * upperLength - lowerLength * lowerLength) /
                     (2.0 * reach * upperLength),
                 -1.0, 1.0);
  const double cosElbow =
      std::clamp((reach * reach - upperLength * upperLength - lowerLength * lowerLength) /
                     (2.0 * upperLength * lowerLength),
                 -1.0, 1.0);

  const double upperWorldAngle = targetAngle - bendSign * std::acos(cosShoulder);
  const double elbowLocalAngle = bendSign * std::acos(cosElbow);
  outUpperLocalAngle = WrapAngleRadians(upperWorldAngle - parentWorldAngle);
  outLowerLocalAngle = WrapAngleRadians(elbowLocalAngle);
}

namespace {

bool IsValidBoneIndex(int index, std::size_t boneCount) {
  return index >= 0 && static_cast<std::size_t>(index) < boneCount;
}

double ResolveUpperLimbLength(const Bone& upperBone, const Bone& lowerBone, int upperBoneIndex) {
  const double restOffset = lowerBone.restPosition.length();
  return (lowerBone.parentIndex == upperBoneIndex && restOffset > kEpsilon) ? restOffset
                                                                            : upperBone.length;
}

}  // namespace

void Skeleton2D::solveTwoBoneIkConstraint(const TwoBoneIkConstraint& constraint) {
  if (!constraint.enabled || constraint.weight <= 0.0 ||
      !IsValidBoneIndex(constraint.upperBoneIndex, bones_.size()) ||
      !IsValidBoneIndex(constraint.lowerBoneIndex, bones_.size())) {
    return;
  }
  const std::size_t upperIdx = static_cast<std::size_t>(constraint.upperBoneIndex);
  const std::size_t lowerIdx = static_cast<std::size_t>(constraint.lowerBoneIndex);
  const Bone& upperBone = bones_[upperIdx];
  const Bone& lowerBone = bones_[lowerIdx];
  const double upperLen = ResolveUpperLimbLength(upperBone, lowerBone, constraint.upperBoneIndex);
  if (upperLen <= kEpsilon || lowerBone.length <= kEpsilon) {
    return;
  }

  const double parentWorldAngle =
      upperBone.parentIndex >= 0
          ? WorldRotationOf(
                worldPoses_[static_cast<std::size_t>(upperBone.parentIndex)].rigFromBone)
          : 0.0;
  const int bendSign = constraint.bendDirection != 0
                           ? constraint.bendDirection
                           : (lowerBone.restRotationRadians < 0.0 ? -1 : 1);

  double solvedUpper = 0.0;
  double solvedLower = 0.0;
  SolveTwoBoneIk(worldPoses_[upperIdx].headPosition, parentWorldAngle, upperLen, lowerBone.length,
                 constraint.targetPosition, bendSign, solvedUpper, solvedLower);

  const double w = std::clamp(constraint.weight, 0.0, 1.0);
  poses_[upperIdx].rotationRadians = ClampRotation(
      upperBone, poses_[upperIdx].rotationRadians +
                     WrapAngleRadians(solvedUpper - poses_[upperIdx].rotationRadians) * w);
  poses_[lowerIdx].rotationRadians = ClampRotation(
      lowerBone, poses_[lowerIdx].rotationRadians +
                     WrapAngleRadians(solvedLower - poses_[lowerIdx].rotationRadians) * w);
  updateSubtreeWorldPoses(constraint.upperBoneIndex);
}

void Skeleton2D::solveLookAtConstraint(const LookAtConstraint& constraint) {
  if (!constraint.enabled || constraint.weight <= 0.0 || constraint.boneIndex < 0 ||
      static_cast<std::size_t>(constraint.boneIndex) >= bones_.size()) {
    return;
  }
  const std::size_t idx = static_cast<std::size_t>(constraint.boneIndex);
  const Bone& bone = bones_[idx];
  const Vector2d toTarget = constraint.targetPosition - worldPoses_[idx].headPosition;
  if (toTarget.lengthSquared() <= 1e-12) {
    return;
  }
  const double parentWorldAngle =
      bone.parentIndex >= 0
          ? WorldRotationOf(worldPoses_[static_cast<std::size_t>(bone.parentIndex)].rigFromBone)
          : 0.0;
  const double desiredWorldAngle = std::atan2(toTarget.y, toTarget.x) + constraint.aimOffsetRadians;
  const double desiredLocal = WrapAngleRadians(desiredWorldAngle - parentWorldAngle);
  const double w = std::clamp(constraint.weight, 0.0, 1.0);
  poses_[idx].rotationRadians =
      ClampRotation(bone, poses_[idx].rotationRadians +
                              WrapAngleRadians(desiredLocal - poses_[idx].rotationRadians) * w);
  updateSubtreeWorldPoses(constraint.boneIndex);
}

void Skeleton2D::evaluateWorldPoses() {
  if (restPosesDirty_) {
    computeRestWorldPoses();
  }
  evaluateFkPoses();
  for (const TwoBoneIkConstraint& ik : twoBoneIks_) {
    solveTwoBoneIkConstraint(ik);
  }
  for (const LookAtConstraint& lookAt : lookAts_) {
    solveLookAtConstraint(lookAt);
  }
}

void Skeleton2D::stepSingleSpring(std::size_t index, double subDt) {
  const SpringConstraint& spring = springs_[index];
  if (!spring.enabled || spring.weight <= 0.0 || spring.boneIndex < 0 ||
      static_cast<std::size_t>(spring.boneIndex) >= bones_.size()) {
    return;
  }
  const std::size_t boneIdx = static_cast<std::size_t>(spring.boneIndex);
  const Bone& bone = bones_[boneIdx];
  SpringState& state = springStates_[index];

  const Vector2d headPos = worldPoses_[boneIdx].headPosition;
  const double targetWorldAngle = WorldRotationOf(worldPoses_[boneIdx].rigFromBone);
  if (!state.initialized) {
    state.worldAngleRadians = targetWorldAngle;
    state.angularVelocity = 0.0;
    state.prevHeadPosition = headPos;
    state.prevHeadVelocity = Vector2d::Zero();
    state.initialized = true;
    return;
  }

  const Vector2d headVel = (headPos - state.prevHeadPosition) / subDt;
  const Vector2d headAccel = (headVel - state.prevHeadVelocity) / subDt;
  state.prevHeadPosition = headPos;
  state.prevHeadVelocity = headVel;

  const double effLen = std::max(4.0, bone.length);
  const Vector2d extAccel(-headAccel.x, spring.gravity - headAccel.y);
  const double perpAccel = -std::sin(state.worldAngleRadians) * extAccel.x +
                           std::cos(state.worldAngleRadians) * extAccel.y;

  const double angleOffset = WrapAngleRadians(state.worldAngleRadians - targetWorldAngle);
  const double angularAccel =
      -spring.stiffness * angleOffset - spring.damping * state.angularVelocity + perpAccel / effLen;
  state.angularVelocity += angularAccel * subDt;
  state.worldAngleRadians =
      WrapAngleRadians(state.worldAngleRadians + state.angularVelocity * subDt);

  const double newOffset = WrapAngleRadians(state.worldAngleRadians - targetWorldAngle);
  const double clampedOffset =
      std::clamp(newOffset, -spring.maxAngleRadians, spring.maxAngleRadians);
  if (clampedOffset != newOffset) {
    state.worldAngleRadians = WrapAngleRadians(targetWorldAngle + clampedOffset);
    state.angularVelocity *= 0.25;
  }

  const double parentWorldAngle =
      bone.parentIndex >= 0
          ? WorldRotationOf(worldPoses_[static_cast<std::size_t>(bone.parentIndex)].rigFromBone)
          : 0.0;
  const double springLocal = WrapAngleRadians(state.worldAngleRadians - parentWorldAngle);
  const double w = std::clamp(spring.weight, 0.0, 1.0);
  poses_[boneIdx].rotationRadians =
      ClampRotation(bone, poses_[boneIdx].rotationRadians +
                              WrapAngleRadians(springLocal - poses_[boneIdx].rotationRadians) * w);
  updateSubtreeWorldPoses(spring.boneIndex);
}

void Skeleton2D::stepSprings(double dt) {
  if (!std::isfinite(dt) || !(dt > 0.0) || springs_.empty()) {
    return;
  }
  const int substeps =
      std::clamp(static_cast<int>(std::ceil(dt / kMaxSpringSubstep)), 1, kMaxSpringSubsteps);
  const double subDt = std::min(dt / static_cast<double>(substeps), kMaxSpringSubstep);
  for (int step = 0; step < substeps; ++step) {
    for (std::size_t i = 0; i < springs_.size(); ++i) {
      stepSingleSpring(i, subDt);
    }
  }
}

std::vector<VertexInfluence> Skeleton2D::computeAutomaticWeights(
    const Path& restPathInRigSpace, std::span<const int> allowedBoneIndices,
    double distanceFalloff) const {
  std::vector<int> candidates;
  if (!allowedBoneIndices.empty()) {
    for (int idx : allowedBoneIndices) {
      if (idx >= 0 && static_cast<std::size_t>(idx) < bones_.size()) {
        candidates.push_back(idx);
      }
    }
  } else {
    candidates.reserve(bones_.size());
    for (std::size_t i = 0; i < bones_.size(); ++i) {
      candidates.push_back(static_cast<int>(i));
    }
  }

  const double falloff = ResolveAutoFalloff(bones_, candidates, distanceFalloff);
  const auto points = restPathInRigSpace.points();
  std::vector<VertexInfluence> result(points.size());
  if (candidates.empty()) {
    return result;
  }

  for (std::size_t pIdx = 0; pIdx < points.size(); ++pIdx) {
    const Vector2d& p = points[pIdx];
    VertexInfluence influence;
    for (int boneIdx : candidates) {
      const BoneWorldPose& restPose = restWorldPoses_[static_cast<std::size_t>(boneIdx)];
      const double dist = DistancePointToSegment(p, restPose.headPosition, restPose.tipPosition);
      const double normDist = dist / falloff;
      const double w = 1.0 / (normDist * normDist + 1e-4);
      influence.add(boneIdx, w);
    }
    influence.normalize();
    result[pIdx] = influence;
  }
  return result;
}

Path Skeleton2D::evaluateSkinnedPath(const SkinnedPathBinding& binding) const {
  const auto restPoints = binding.restPathInRigSpace.points();
  if (restPoints.empty()) {
    return {};
  }

  std::vector<Transform2d> rigFromRestRig(bones_.size());
  for (std::size_t i = 0; i < bones_.size(); ++i) {
    rigFromRestRig[i] = restWorldPoses_[i].boneFromRig * worldPoses_[i].rigFromBone;
  }

  std::vector<Vector2d> deformedRigPoints(restPoints.size());
  for (std::size_t pIdx = 0; pIdx < restPoints.size(); ++pIdx) {
    const Vector2d& p = restPoints[pIdx];
    if (pIdx >= binding.influences.size() || binding.influences[pIdx].count == 0u) {
      deformedRigPoints[pIdx] = p;
      continue;
    }
    const VertexInfluence& inf = binding.influences[pIdx];
    Vector2d blended = Vector2d::Zero();
    double totalWeight = 0.0;
    for (std::uint8_t k = 0; k < inf.count; ++k) {
      const int boneIdx = inf.weights[k].boneIndex;
      if (boneIdx >= 0 && static_cast<std::size_t>(boneIdx) < rigFromRestRig.size()) {
        blended += rigFromRestRig[static_cast<std::size_t>(boneIdx)].transformPosition(p) *
                   inf.weights[k].weight;
        totalWeight += inf.weights[k].weight;
      }
    }
    deformedRigPoints[pIdx] = totalWeight > kEpsilon ? (blended / totalWeight) : p;
  }

  ApplySmoothJointProjection(binding.smoothJoints, deformedRigPoints);

  std::vector<Vector2d> localPoints(deformedRigPoints.size());
  for (std::size_t i = 0; i < deformedRigPoints.size(); ++i) {
    localPoints[i] = binding.pathFromRig.transformPosition(deformedRigPoints[i]);
  }
  return RebuildPathWithPoints(binding.restPathInRigSpace, localPoints);
}

namespace {

void BindRigidEntry(RigidBinding& binding,
                    const std::map<std::string, svg::SVGElement, std::less<>>& byId,
                    std::span<const BoneWorldPose> restWorldPoses) {
  const auto it = byId.find(binding.elementId);
  if (it == byId.end() || !it->second.isa<svg::SVGGraphicsElement>() ||
      !IsValidBoneIndex(binding.boneIndex, restWorldPoses.size())) {
    return;
  }
  const svg::SVGGraphicsElement graphics = it->second.cast<svg::SVGGraphicsElement>();
  const Transform2d rigFromElement = graphics.elementFromWorld();
  Transform2d rigFromParent;
  if (std::optional<svg::SVGElement> parent = graphics.parentElement();
      parent.has_value() && parent->isa<svg::SVGGraphicsElement>() &&
      parent->type() != svg::ElementType::SVG) {
    rigFromParent = parent->cast<svg::SVGGraphicsElement>().elementFromWorld();
  }
  binding.boneFromElement =
      rigFromElement * restWorldPoses[static_cast<std::size_t>(binding.boneIndex)].boneFromRig;
  binding.parentFromRig = SafeInverse(rigFromParent);
  binding.bound = true;
}

void ApplyBoneDelta(const Bone& bone, const Transform2DValue& value, BonePose& pose) {
  if ((value.authoredChannels & Transform2DValue::kPosX) != 0u) {
    pose.position.x = bone.restPosition.x + value.position.x;
  }
  if ((value.authoredChannels & Transform2DValue::kPosY) != 0u) {
    pose.position.y = bone.restPosition.y + value.position.y;
  }
  if ((value.authoredChannels & Transform2DValue::kRotation) != 0u) {
    pose.rotationRadians = bone.restRotationRadians + value.rotationRadians;
  }
  if ((value.authoredChannels & Transform2DValue::kScaleX) != 0u) {
    pose.scale.x = bone.restScale.x * value.scale.x;
  }
  if ((value.authoredChannels & Transform2DValue::kScaleY) != 0u) {
    pose.scale.y = bone.restScale.y * value.scale.y;
  }
}

void ApplyTargetPositionOverride(const Transform2DValue& value, Vector2d& targetPosition) {
  if ((value.authoredChannels & Transform2DValue::kPosX) != 0u) {
    targetPosition.x = value.position.x;
  }
  if ((value.authoredChannels & Transform2DValue::kPosY) != 0u) {
    targetPosition.y = value.position.y;
  }
}

}  // namespace

void Skeleton2D::bindDocument(svg::SVGDocument& document) {
  computeRestWorldPoses();
  evaluateWorldPoses();

  std::map<std::string, svg::SVGElement, std::less<>> byId;
  CollectElementsById(document.svgElement(), byId);

  for (RigidBinding& binding : rigidBindings_) {
    BindRigidEntry(binding, byId, restWorldPoses_);
  }

  for (SkinnedPathBinding& skin : skinnedPaths_) {
    const auto it = byId.find(skin.elementId);
    if (it == byId.end() || !it->second.isa<svg::SVGPathElement>()) {
      continue;
    }
    const svg::SVGPathElement pathElem = it->second.cast<svg::SVGPathElement>();
    const Transform2d rigFromPath = pathElem.elementFromWorld();
    const Path localRest = BuildNormalizedPath(pathElem);
    skin.restPathInRigSpace = localRest.transformed(rigFromPath);
    skin.pathFromRig = SafeInverse(rigFromPath);
    skin.smoothJoints = DetectSmoothCubicJoints(skin.restPathInRigSpace);
    if (!skin.hasExplicitWeights ||
        skin.influences.size() != skin.restPathInRigSpace.points().size()) {
      skin.influences = computeAutomaticWeights(skin.restPathInRigSpace, skin.allowedBoneIndices,
                                                skin.distanceFalloff);
    }
    skin.bound = true;
  }
}

void Skeleton2D::applyClipSample(const ClipSample& sample) {
  for (const auto& [target, value] : sample.transforms) {
    if (target.starts_with("ik:")) {
      if (TwoBoneIkConstraint* ik = findTwoBoneIk(std::string_view(target).substr(3u))) {
        ApplyTargetPositionOverride(value, ik->targetPosition);
      }
    } else if (target.starts_with("lookat:")) {
      if (LookAtConstraint* lookAt = findLookAt(std::string_view(target).substr(7u))) {
        ApplyTargetPositionOverride(value, lookAt->targetPosition);
      }
    } else if (const int boneIdx = findBoneIndex(target); boneIdx >= 0) {
      ApplyBoneDelta(bones_[static_cast<std::size_t>(boneIdx)], value,
                     poses_[static_cast<std::size_t>(boneIdx)]);
    }
  }

  for (const auto& [slotName, optionId] : sample.sprites) {
    (void)setSlot(slotName, optionId);
  }
  for (const auto& [key, color] : sample.colors) {
    setColorVariable(TargetFromChannelKey(key), color.toHexString());
  }
  applyNumericOverrides(sample.numbers);
  elementOpacities_ = sample.opacities;
  elementVisibilities_ = sample.visibilities;
  if (!sample.drawOrder.empty()) {
    drawOrder_ = sample.drawOrder;
  }
}

void Skeleton2D::applyNumericOverrides(const std::map<std::string, double, std::less<>>& numbers) {
  for (const auto& [key, val] : numbers) {
    if (!key.ends_with(":weight")) {
      continue;
    }
    const std::string_view target = TargetFromChannelKey(key);
    if (TwoBoneIkConstraint* ik = findTwoBoneIk(target)) {
      ik->weight = std::clamp(val, 0.0, 1.0);
    } else if (LookAtConstraint* lookAt = findLookAt(target)) {
      lookAt->weight = std::clamp(val, 0.0, 1.0);
    }
  }
}

void Skeleton2D::applyToDocument(svg::SVGDocument& document) const {
  std::map<std::string, svg::SVGElement, std::less<>> byId;
  CollectElementsById(document.svgElement(), byId);

  for (const RigidBinding& binding : rigidBindings_) {
    if (!binding.bound || binding.boneIndex < 0 ||
        static_cast<std::size_t>(binding.boneIndex) >= worldPoses_.size()) {
      continue;
    }
    const auto it = byId.find(binding.elementId);
    if (it == byId.end() || !it->second.isa<svg::SVGGraphicsElement>()) {
      continue;
    }
    svg::SVGGraphicsElement graphics = it->second.cast<svg::SVGGraphicsElement>();
    const Transform2d rigFromElement =
        binding.boneFromElement *
        worldPoses_[static_cast<std::size_t>(binding.boneIndex)].rigFromBone;
    const Transform2d parentFromElement = rigFromElement * binding.parentFromRig;
    graphics.setTransform(parentFromElement);
  }

  for (const SkinnedPathBinding& skin : skinnedPaths_) {
    if (!skin.bound) {
      continue;
    }
    const auto it = byId.find(skin.elementId);
    if (it == byId.end() || !it->second.isa<svg::SVGPathElement>()) {
      continue;
    }
    svg::SVGPathElement pathElem = it->second.cast<svg::SVGPathElement>();
    pathElem.setSpline(evaluateSkinnedPath(skin));
  }

  ApplySlotsToDom(slots_, byId);
  ApplyColorVariablesToDom(colorVariables_, colorBindings_, document, byId);
  ApplyOverridesToDom(elementOpacities_, elementVisibilities_, byId);
  ApplyDrawOrderToDom(drawOrder_, byId);
}

}  // namespace donner::engine
