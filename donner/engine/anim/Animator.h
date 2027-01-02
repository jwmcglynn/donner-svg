#pragma once
/// @file

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "donner/engine/anim/Clip.h"

namespace donner::engine {

/// Comparison operator for an \ref AnimatorTransition condition.
enum class ConditionOp : std::uint8_t {
  Equal,         ///< Numeric/bool equality.
  NotEqual,      ///< Numeric/bool inequality.
  Greater,       ///< Numeric `>`.
  GreaterEqual,  ///< Numeric `>=`.
  Less,          ///< Numeric `<`.
  LessEqual,     ///< Numeric `<=`.
  Trigger,       ///< Fires when the named trigger is armed; consumed on transition.
};

/// Stream formatter for \ref ConditionOp.
inline std::ostream& operator<<(std::ostream& os, ConditionOp op) {
  switch (op) {
    case ConditionOp::Equal: return os << "Equal";
    case ConditionOp::NotEqual: return os << "NotEqual";
    case ConditionOp::Greater: return os << "Greater";
    case ConditionOp::GreaterEqual: return os << "GreaterEqual";
    case ConditionOp::Less: return os << "Less";
    case ConditionOp::LessEqual: return os << "LessEqual";
    case ConditionOp::Trigger: return os << "Trigger";
  }
  return os << "Unknown";
}

/// One predicate evaluated on an \ref Animator parameter.
struct TransitionCondition {
  std::string parameter;                ///< Parameter or trigger name.
  ConditionOp op = ConditionOp::Equal;  ///< Comparison kind.
  double threshold = 0.0;               ///< Numeric threshold (also 0/1 for bools).
};

/// 1D blend tree that smoothly interpolates clips over a single numeric parameter.
struct BlendTree1D {
  /// One clip positioned at a parameter threshold.
  struct Entry {
    double threshold = 0.0;      ///< Parameter value where this clip has weight 1.
    const Clip* clip = nullptr;  ///< Borrowed clip pointer (must outlive the Animator).
  };

  std::string parameter;       ///< Float parameter driving the blend.
  std::vector<Entry> entries;  ///< Entries (sorted by threshold when added).
};

/// One state inside an \ref AnimatorLayer.
struct AnimatorState {
  std::string name;                      ///< Unique state name within the layer.
  const Clip* clip = nullptr;            ///< Single clip (ignored if `blendTree` is set).
  std::optional<BlendTree1D> blendTree;  ///< Optional 1D blend tree over a float parameter.
  double speed = 1.0;                    ///< Playback speed multiplier (`>= 0`).
  bool loop = true;                      ///< Used for blend trees; clips use `Clip::loop`.
};

/// Transition rule between two states in an \ref AnimatorLayer.
struct AnimatorTransition {
  std::string fromState;                        ///< Source state name, or empty for any state.
  std::string toState;                          ///< Destination state name.
  double blendDuration = 0.0;                   ///< Cross-fade duration in seconds.
  bool hasExitTime = false;                     ///< Wait until normalized state time >= `exitTime`.
  double exitTime = 1.0;                        ///< Normalized exit time in `[0, 1]`.
  std::vector<TransitionCondition> conditions;  ///< All conditions must hold to transition.
};

/// Restricts which targets an \ref AnimatorLayer affects.
struct LayerMask {
  bool allowAll = true;                        ///< When true, every target is allowed.
  std::set<std::string, std::less<>> targets;  ///< Allowed target IDs when `!allowAll`.
};

/// How an \ref AnimatorLayer combines with layers beneath it.
enum class LayerBlendMode : std::uint8_t {
  Override,  ///< Linearly blends over lower layers by layer weight.
  Additive,  ///< Adds transform and numeric deltas onto lower layers by layer weight.
};

/// Stream formatter for \ref LayerBlendMode.
inline std::ostream& operator<<(std::ostream& os, LayerBlendMode mode) {
  switch (mode) {
    case LayerBlendMode::Override: return os << "Override";
    case LayerBlendMode::Additive: return os << "Additive";
  }
  return os << "Unknown";
}

/// Definition of one state-machine layer inside an \ref Animator.
struct AnimatorLayer {
  std::string name;                                     ///< Layer name.
  double weight = 1.0;                                  ///< Layer blend weight in `[0, 1]`.
  LayerBlendMode blendMode = LayerBlendMode::Override;  ///< Layer combination mode.
  LayerMask mask;                                       ///< Optional target filter mask.
  std::string defaultState;                             ///< Initial state name.
  std::vector<AnimatorState> states;                    ///< States owned by this layer.
  std::vector<AnimatorTransition> transitions;          ///< Transition rules evaluated in order.
};

/// An event emitted during \ref Animator::advance.
struct FiredEvent {
  std::string layerName;             ///< Layer that emitted the event.
  std::string stateName;             ///< State that emitted the event.
  const ClipEvent* event = nullptr;  ///< Borrowed pointer into the owning \ref Clip.
};

/**
 * Multi-layer animation state machine with conditioned transitions, cross-fade blending, triggers,
 * layer masks, 1D blend trees, and deterministic event dispatch.
 *
 * Event timing: after entering a state, the first advance covers `[0, dt]` so events at time 0
 * fire once on entry (including `advance(0)`). Subsequent advances cover `(previous, current]`,
 * firing each crossed event exactly once per pass regardless of step size.
 */
class Animator {
public:
  /// Adds a state-machine layer and enters its default state if present.
  void addLayer(AnimatorLayer layer);

  /// Updates the blend weight of \p layerName in `[0, 1]`.
  void setLayerWeight(std::string_view layerName, double weight);

  /// Sets a floating-point parameter.
  void setFloat(std::string_view name, double value);

  /// Gets a floating-point parameter (0.0 if unset).
  [[nodiscard]] double getFloat(std::string_view name) const;

  /// Sets an integer parameter.
  void setInt(std::string_view name, int value);

  /// Gets an integer parameter (0 if unset).
  [[nodiscard]] int getInt(std::string_view name) const;

  /// Sets a boolean parameter.
  void setBool(std::string_view name, bool value);

  /// Gets a boolean parameter (false if unset).
  [[nodiscard]] bool getBool(std::string_view name) const;

  /// Arms a one-shot trigger parameter.
  void setTrigger(std::string_view name);

  /// Clears a trigger parameter without consuming it.
  void resetTrigger(std::string_view name);

  /// Returns true if the trigger is currently armed.
  [[nodiscard]] bool hasTrigger(std::string_view name) const;

  /// Forces \p layerName (or layer 0 if empty) into \p stateName, optionally cross-fading over
  /// \p blendDuration seconds.
  bool play(std::string_view stateName, std::string_view layerName = "",
            double blendDuration = 0.0);

  /// Advances all layers by \p dt seconds (negative or non-finite values are treated as 0) and
  /// appends all crossed clip events to \p firedEvents.
  void advance(double dt, std::vector<FiredEvent>& firedEvents);

  /// Samples and composites all layers into one \ref ClipSample.
  [[nodiscard]] ClipSample sample() const;

  /// Returns the active state name on \p layerName (or layer 0 if empty), or empty if none.
  [[nodiscard]] std::string currentState(std::string_view layerName = "") const;

  /// Returns the playback time in seconds of the active state on \p layerName (or layer 0).
  [[nodiscard]] double currentStateTime(std::string_view layerName = "") const;

  /// Returns true when the active state on \p layerName is currently cross-fading.
  [[nodiscard]] bool isTransitioning(std::string_view layerName = "") const;

private:
  struct StatePlayback {
    int stateIndex = -1;
    double time = 0.0;
    bool startPending = false;
    bool finished = false;
  };

  struct LayerRuntime {
    AnimatorLayer config;
    StatePlayback active;
    StatePlayback previous;
    double blendElapsed = 0.0;
    double blendDuration = 0.0;
    bool blending = false;
  };

  int findLayerIndex(std::string_view layerName) const;
  static int findStateIndex(const AnimatorLayer& layer, std::string_view stateName);
  double stateDuration(const AnimatorState& state) const;
  bool stateLoops(const AnimatorState& state) const;
  bool evaluateCondition(const TransitionCondition& condition) const;
  bool evaluateTransition(const LayerRuntime& layer, const AnimatorTransition& transition) const;
  void consumeTransitionTriggers(const AnimatorTransition& transition);
  void advancePlayback(const AnimatorLayer& layer, StatePlayback& playback, double dt,
                       bool emitEvents, std::vector<FiredEvent>& firedEvents) const;
  ClipSample sampleState(const AnimatorState& state, double time) const;
  ClipSample sampleLayer(const LayerRuntime& layer) const;

  std::vector<LayerRuntime> layers_;
  std::map<std::string, double, std::less<>> floats_;
  std::map<std::string, int, std::less<>> ints_;
  std::map<std::string, bool, std::less<>> bools_;
  std::set<std::string, std::less<>> triggers_;
};

}  // namespace donner::engine
