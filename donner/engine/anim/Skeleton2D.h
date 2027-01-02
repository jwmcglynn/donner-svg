#pragma once
/// @file

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/engine/anim/Clip.h"
#include "donner/svg/SVGDocument.h"

namespace donner::engine {

/// Definition of a single bone in a \ref Skeleton2D hierarchy.
struct Bone {
  std::string id;                            ///< Unique bone identifier.
  int parentIndex = -1;                      ///< Parent bone index, or `-1` for a root bone.
  Vector2d restPosition = Vector2d::Zero();  ///< Parent-local rest position.
  double restRotationRadians = 0.0;          ///< Parent-local rest rotation in radians.
  Vector2d restScale{1.0, 1.0};              ///< Parent-local rest scale.
  double length = 0.0;                       ///< Bone length along local `+X`.
  double minRotationRadians = -std::numeric_limits<double>::infinity();  ///< Min local rotation.
  double maxRotationRadians = std::numeric_limits<double>::infinity();   ///< Max local rotation.
};

/// Animated parent-local pose of one bone.
struct BonePose {
  Vector2d position = Vector2d::Zero();  ///< Local position.
  double rotationRadians = 0.0;          ///< Local rotation in radians.
  Vector2d scale{1.0, 1.0};              ///< Local scale.
};

/// Evaluated rig-space transform and endpoints of one bone.
struct BoneWorldPose {
  Transform2d rigFromBone;                   ///< Maps bone-local points into rig space.
  Transform2d boneFromRig;                   ///< Inverse of `rigFromBone`.
  Vector2d headPosition = Vector2d::Zero();  ///< Bone pivot position in rig space.
  Vector2d tipPosition = Vector2d::Zero();   ///< Bone tip `(length, 0)` in rig space.
};

/// Rigidly binds an SVG graphics element to one bone at its rest offset.
struct RigidBinding {
  std::string elementId;        ///< Target SVG element ID.
  int boneIndex = -1;           ///< Driving bone index.
  Transform2d boneFromElement;  ///< Rest transform mapping element local space into bone space.
  Transform2d parentFromRig;    ///< Cached inverse of the element parent's rig transform.
  bool bound = false;           ///< True after \ref Skeleton2D::bindDocument captured rest state.
};

/// One bone weight entry inside a \ref VertexInfluence.
struct BoneWeight {
  int boneIndex = -1;   ///< Bone index.
  double weight = 0.0;  ///< Non-negative influence weight.

  /// Equality operator.
  bool operator==(const BoneWeight& other) const = default;
};

/// Up to four normalized bone weights attached to a single path point.
struct VertexInfluence {
  /// Maximum bone influences supported per point.
  static constexpr std::size_t kMaxInfluences = 4u;

  std::array<BoneWeight, kMaxInfluences> weights{};  ///< Bone weights (first `count` valid).
  std::uint8_t count = 0;                            ///< Number of active weights in `[0, 4]`.

  /// Adds a weight entry if space remains and \p weight is positive.
  void add(int boneIndex, double weight);

  /// Normalizes active weights so their sum equals 1.0.
  void normalize();
};

/// Smoothness record for an interior cubic Bezier anchor whose handles were collinear at rest.
struct SmoothCubicJoint {
  std::size_t inHandleIndex = 0;   ///< Incoming control point index in `Path::points()`.
  std::size_t anchorIndex = 0;     ///< On-curve anchor index in `Path::points()`.
  std::size_t outHandleIndex = 0;  ///< Outgoing control point index in `Path::points()`.
};

/// Skins an SVG `<path>` element using up to four bone weights per control/anchor point.
struct SkinnedPathBinding {
  std::string elementId;                    ///< Target `<path>` element ID.
  std::vector<int> allowedBoneIndices;      ///< Restricts automatic weights when non-empty.
  double distanceFalloff = 0.0;             ///< Falloff scale (<= 0 picks automatically).
  Path restPathInRigSpace;                  ///< Normalized rest path in rig space.
  Transform2d pathFromRig;                  ///< Maps rig space back into the `<path>` local space.
  std::vector<VertexInfluence> influences;  ///< One influence record per point in rest path.
  std::vector<SmoothCubicJoint> smoothJoints;  ///< Originally smooth joints kept G1-smooth.
  bool hasExplicitWeights = false;             ///< True when weights were authored explicitly.
  bool bound = false;                          ///< True after \ref Skeleton2D::bindDocument.
};

/// Runtime-swappable visual part group (e.g. hat, shirt, scarf).
struct Slot {
  std::string name;                           ///< Slot name.
  std::vector<std::string> optionElementIds;  ///< Element IDs representing swappable options.
  std::string activeElementId;                ///< Currently visible element ID (empty = none).
};

/// Binds a named color variable to an element's presentation attribute (`fill` or `stroke`).
struct ColorVariableBinding {
  std::string elementId;     ///< Target SVG element ID.
  std::string attribute;     ///< Presentation attribute name (`"fill"` or `"stroke"`).
  std::string variableName;  ///< Name of the color variable.
};

/// Analytic two-bone inverse-kinematics constraint for a parent-child limb.
struct TwoBoneIkConstraint {
  std::string id;                              ///< Constraint identifier.
  int upperBoneIndex = -1;                     ///< Root bone index of the two-bone limb.
  int lowerBoneIndex = -1;                     ///< Child bone index (parent must be upper).
  Vector2d targetPosition = Vector2d::Zero();  ///< Desired end-effector position in rig space.
  int bendDirection = 1;                       ///< `+1`, `-1`, or `0` to infer from rest pose.
  double weight = 1.0;                         ///< Blend weight `[0, 1]` between FK and IK.
  bool enabled = true;                         ///< Whether this constraint is active.
};

/// Orients a single bone so its local `+X` axis (plus offset) points toward a rig-space target.
struct LookAtConstraint {
  std::string id;                              ///< Constraint identifier.
  int boneIndex = -1;                          ///< Bone to orient.
  Vector2d targetPosition = Vector2d::Zero();  ///< Aim target in rig space.
  double aimOffsetRadians = 0.0;               ///< Constant angular offset in radians.
  double weight = 1.0;                         ///< Blend weight `[0, 1]` between FK and aim.
  bool enabled = true;                         ///< Whether this constraint is active.
};

/// Secondary spring-damper simulation for loose bones such as scarves, capes, or hair.
struct SpringConstraint {
  std::string id;                ///< Constraint identifier.
  int boneIndex = -1;            ///< Driven bone index.
  double stiffness = 120.0;      ///< Spring stiffness (rad/s^2 per rad).
  double damping = 12.0;         ///< Angular damping coefficient (1/s).
  double gravity = 0.0;          ///< Downward rig-space acceleration (`+Y` is down in SVG).
  double maxAngleRadians = 1.2;  ///< Maximum angular deflection from the animated target angle.
  double weight = 1.0;           ///< Blend weight `[0, 1]`.
  bool enabled = true;           ///< Whether this spring is active.
};

/**
 * 2D skeletal rig supporting FK/IK posing, look-at aiming, spring physics, rigid SVG bindings,
 * weighted smooth-curve SVG path skinning, swappable slots, color variables, and draw order.
 */
class Skeleton2D {
public:
  /// Adds a bone and returns its zero-based index. Parents must be added before children.
  int addBone(Bone bone);

  /// Finds a bone index by ID, or `-1` if not found.
  [[nodiscard]] int findBoneIndex(std::string_view id) const;

  /// Returns all bone definitions.
  [[nodiscard]] std::span<const Bone> bones() const { return bones_; }

  /// Returns mutable access to a bone's current local pose.
  BonePose& bonePose(int boneIndex) { return poses_[static_cast<std::size_t>(boneIndex)]; }

  /// Returns a bone's current local pose.
  [[nodiscard]] const BonePose& bonePose(int boneIndex) const {
    return poses_[static_cast<std::size_t>(boneIndex)];
  }

  /// Returns the latest evaluated rest world pose for \p boneIndex.
  [[nodiscard]] const BoneWorldPose& restWorldPose(int boneIndex) const {
    return restWorldPoses_[static_cast<std::size_t>(boneIndex)];
  }

  /// Returns the latest evaluated posed world pose for \p boneIndex.
  [[nodiscard]] const BoneWorldPose& worldPose(int boneIndex) const {
    return worldPoses_[static_cast<std::size_t>(boneIndex)];
  }

  /// Resets all bone local poses to their rest pose and resets spring states.
  void resetToRestPose();

  /// Resets spring dynamics to the current animated pose without altering bone poses.
  void resetSprings();

  /// Adds a rigid SVG element binding.
  void addRigidBinding(RigidBinding binding);

  /// Returns all rigid bindings.
  [[nodiscard]] std::span<const RigidBinding> rigidBindings() const { return rigidBindings_; }

  /// Adds a skinned SVG `<path>` binding.
  void addSkinnedPathBinding(SkinnedPathBinding binding);

  /// Returns all skinned path bindings.
  [[nodiscard]] std::span<const SkinnedPathBinding> skinnedPathBindings() const {
    return skinnedPaths_;
  }

  /// Adds a runtime-swappable part slot.
  void addSlot(Slot slot);

  /// Registers \p elementId as an option of \p slotName (creating the slot if absent).
  void addSlotOption(std::string_view slotName, std::string_view elementId,
                     bool makeDefault = false);

  /// Sets the active element ID for \p slotName. Returns false if the slot does not exist.
  bool setSlot(std::string_view slotName, std::string_view activeElementId);

  /// Returns the active element ID for \p slotName, or empty string if unknown/hidden.
  [[nodiscard]] std::string activeSlotOption(std::string_view slotName) const;

  /// Returns all slots.
  [[nodiscard]] std::span<const Slot> slots() const { return slots_; }

  /// Adds a color variable binding to an SVG element attribute.
  void addColorVariableBinding(ColorVariableBinding binding);

  /// Sets the color value (CSS color string such as `#ff5500`) for \p variableName.
  void setColorVariable(std::string_view variableName, std::string_view colorValue);

  /// Gets the current color value for \p variableName, or empty string if unset.
  [[nodiscard]] std::string colorVariable(std::string_view variableName) const;

  /// Sets back-to-front draw order for sibling SVG elements by ID.
  void setDrawOrder(std::vector<std::string> elementIds);

  /// Returns the current draw order override.
  [[nodiscard]] std::span<const std::string> drawOrder() const { return drawOrder_; }

  /// Adds a two-bone IK constraint.
  void addTwoBoneIk(TwoBoneIkConstraint constraint);

  /// Finds a mutable two-bone IK constraint by ID, or nullptr.
  [[nodiscard]] TwoBoneIkConstraint* findTwoBoneIk(std::string_view id);

  /// Returns all two-bone IK constraints.
  [[nodiscard]] std::span<const TwoBoneIkConstraint> twoBoneIkConstraints() const {
    return twoBoneIks_;
  }

  /// Adds a look-at constraint.
  void addLookAt(LookAtConstraint constraint);

  /// Finds a mutable look-at constraint by ID, or nullptr.
  [[nodiscard]] LookAtConstraint* findLookAt(std::string_view id);

  /// Returns all look-at constraints.
  [[nodiscard]] std::span<const LookAtConstraint> lookAtConstraints() const { return lookAts_; }

  /// Adds a spring constraint for a loose bone.
  void addSpring(SpringConstraint constraint);

  /// Finds a mutable spring constraint by ID, or nullptr.
  [[nodiscard]] SpringConstraint* findSpring(std::string_view id);

  /// Returns all spring constraints.
  [[nodiscard]] std::span<const SpringConstraint> springConstraints() const { return springs_; }

  /// Computes automatic up-to-4 bone weights for each point in \p restPathInRigSpace from shortest
  /// distance to rest bone segments.
  [[nodiscard]] std::vector<VertexInfluence> computeAutomaticWeights(
      const Path& restPathInRigSpace, std::span<const int> allowedBoneIndices = {},
      double distanceFalloff = 0.0) const;

  /// Evaluates a skinned path binding under the current posed world transforms and returns the
  /// deformed path in path-local coordinates with smooth cubic joints preserved.
  [[nodiscard]] Path evaluateSkinnedPath(const SkinnedPathBinding& binding) const;

  /// Captures rest transforms and rest path geometry/weights from \p document.
  void bindDocument(svg::SVGDocument& document);

  /// Applies a \ref ClipSample to bone poses, IK/look-at targets, slots, color variables,
  /// draw order, and element opacity/visibility overrides.
  void applyClipSample(const ClipSample& sample);

  /// Evaluates rest poses (if needed), FK world poses, two-bone IK, and look-at constraints.
  void evaluateWorldPoses();

  /// Steps spring physics by \p dt seconds after \ref evaluateWorldPoses and refreshes world poses.
  void stepSprings(double dt);

  /// Writes the evaluated rig pose, skinned paths, slots, color variables, overrides, and draw
  /// order to \p document.
  void applyToDocument(svg::SVGDocument& document) const;

  /// Analytic two-bone IK helper solving upper/lower local rotations (radians) in parent-local
  /// space for a limb with lengths \p upperLength and \p lowerLength.
  static void SolveTwoBoneIk(const Vector2d& rootPos, double parentWorldAngle, double upperLength,
                             double lowerLength, const Vector2d& targetPos, int bendDirection,
                             double& outUpperLocalAngle, double& outLowerLocalAngle);

private:
  struct SpringState {
    double worldAngleRadians = 0.0;
    double angularVelocity = 0.0;
    Vector2d prevHeadPosition = Vector2d::Zero();
    Vector2d prevHeadVelocity = Vector2d::Zero();
    bool initialized = false;
  };

  void computeRestWorldPoses();
  void evaluateFkPoses();
  void solveTwoBoneIkConstraint(const TwoBoneIkConstraint& constraint);
  void solveLookAtConstraint(const LookAtConstraint& constraint);
  void stepSingleSpring(std::size_t index, double subDt);
  void updateSubtreeWorldPoses(int rootBoneIndex);
  void applyNumericOverrides(const std::map<std::string, double, std::less<>>& numbers);

  std::vector<Bone> bones_;
  std::vector<BonePose> poses_;
  std::vector<BoneWorldPose> restWorldPoses_;
  std::vector<BoneWorldPose> worldPoses_;
  bool restPosesDirty_ = true;

  std::vector<RigidBinding> rigidBindings_;
  std::vector<SkinnedPathBinding> skinnedPaths_;
  std::vector<Slot> slots_;
  std::vector<ColorVariableBinding> colorBindings_;
  std::map<std::string, std::string, std::less<>> colorVariables_;
  std::vector<std::string> drawOrder_;

  std::vector<TwoBoneIkConstraint> twoBoneIks_;
  std::vector<LookAtConstraint> lookAts_;
  std::vector<SpringConstraint> springs_;
  std::vector<SpringState> springStates_;

  std::map<std::string, double, std::less<>> elementOpacities_;
  std::map<std::string, bool, std::less<>> elementVisibilities_;
};

}  // namespace donner::engine
