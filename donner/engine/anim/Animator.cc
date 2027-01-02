#include "donner/engine/anim/Animator.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace donner::engine {
namespace {

constexpr int kMaxWrapsPerAdvance = 64;
constexpr double kEpsilon = 1e-9;

struct BlendBracket {
  const Clip* first = nullptr;
  const Clip* second = nullptr;
  double weight = 0.0;
};

BlendBracket ResolveBlendBracket(const BlendTree1D& tree, double paramValue) {
  if (tree.entries.empty()) {
    return {};
  }
  if (tree.entries.size() == 1u || paramValue <= tree.entries.front().threshold) {
    return BlendBracket{tree.entries.front().clip, nullptr, 0.0};
  }
  if (paramValue >= tree.entries.back().threshold) {
    return BlendBracket{tree.entries.back().clip, nullptr, 0.0};
  }
  for (std::size_t i = 1; i < tree.entries.size(); ++i) {
    if (paramValue <= tree.entries[i].threshold) {
      const auto& a = tree.entries[i - 1u];
      const auto& b = tree.entries[i];
      const double span = b.threshold - a.threshold;
      const double weight = span > kEpsilon ? (paramValue - a.threshold) / span : 0.0;
      return BlendBracket{a.clip, b.clip, weight};
    }
  }
  return BlendBracket{tree.entries.back().clip, nullptr, 0.0};
}

const Clip* DominantClipForBlendTree(const BlendTree1D& tree, double paramValue) {
  if (tree.entries.empty()) {
    return nullptr;
  }
  const Clip* best = tree.entries.front().clip;
  double bestDist = std::abs(paramValue - tree.entries.front().threshold);
  for (const BlendTree1D::Entry& entry : tree.entries) {
    const double dist = std::abs(paramValue - entry.threshold);
    if (dist < bestDist) {
      bestDist = dist;
      best = entry.clip;
    }
  }
  return best;
}

bool CompareNumeric(double value, ConditionOp op, double threshold) {
  switch (op) {
    case ConditionOp::Equal: return std::abs(value - threshold) <= kEpsilon;
    case ConditionOp::NotEqual: return std::abs(value - threshold) > kEpsilon;
    case ConditionOp::Greater: return value > threshold;
    case ConditionOp::GreaterEqual: return value >= threshold;
    case ConditionOp::Less: return value < threshold;
    case ConditionOp::LessEqual: return value <= threshold;
    case ConditionOp::Trigger: return false;
  }
  return false;
}

void EmitClipEvents(const AnimatorLayer& layer, const AnimatorState& state, const Clip* clip,
                    double from, double to, bool includeFrom,
                    std::vector<FiredEvent>& firedEvents) {
  if (clip == nullptr) {
    return;
  }
  std::vector<const ClipEvent*> batch;
  clip->collectEvents(from, to, includeFrom, batch);
  for (const ClipEvent* ev : batch) {
    firedEvents.push_back(FiredEvent{layer.name, state.name, ev});
  }
}

void AdvanceLoopingTime(const AnimatorLayer& layer, const AnimatorState& state,
                        const Clip* eventClip, double duration, double step, bool includeFrom,
                        double& time, std::vector<FiredEvent>& firedEvents) {
  double target = time + step;
  // INVARIANT: Bounded wrap cap prevents an untrusted huge dt on a tiny looping clip from
  // spinning indefinitely while preserving exact chronological event firing across normal wraps.
  for (int wraps = 0; target >= duration && wraps < kMaxWrapsPerAdvance; ++wraps) {
    EmitClipEvents(layer, state, eventClip, time, duration, includeFrom, firedEvents);
    target -= duration;
    time = 0.0;
    includeFrom = true;
  }
  if (target >= duration) {
    target = std::fmod(target, duration);
  }
  EmitClipEvents(layer, state, eventClip, time, target, includeFrom, firedEvents);
  time = target;
}

}  // namespace

void Animator::addLayer(AnimatorLayer layer) {
  for (AnimatorState& state : layer.states) {
    if (state.blendTree.has_value()) {
      auto& entries = state.blendTree->entries;
      std::stable_sort(entries.begin(), entries.end(),
                       [](const BlendTree1D::Entry& a, const BlendTree1D::Entry& b) {
                         return a.threshold < b.threshold;
                       });
    }
  }

  LayerRuntime runtime;
  runtime.config = std::move(layer);
  runtime.config.weight = std::clamp(runtime.config.weight, 0.0, 1.0);
  int startIndex = findStateIndex(runtime.config, runtime.config.defaultState);
  if (startIndex < 0 && !runtime.config.states.empty()) {
    startIndex = 0;
  }
  if (startIndex >= 0) {
    runtime.active.stateIndex = startIndex;
    runtime.active.time = 0.0;
    runtime.active.startPending = true;
    runtime.active.finished = false;
  }
  layers_.push_back(std::move(runtime));
}

void Animator::setLayerWeight(std::string_view layerName, double weight) {
  const int index = findLayerIndex(layerName);
  if (index >= 0) {
    layers_[static_cast<std::size_t>(index)].config.weight =
        std::clamp(std::isfinite(weight) ? weight : 0.0, 0.0, 1.0);
  }
}

void Animator::setFloat(std::string_view name, double value) {
  if (std::isfinite(value)) {
    floats_[std::string(name)] = value;
  }
}

double Animator::getFloat(std::string_view name) const {
  const auto it = floats_.find(name);
  return it == floats_.end() ? 0.0 : it->second;
}

void Animator::setInt(std::string_view name, int value) {
  ints_[std::string(name)] = value;
}

int Animator::getInt(std::string_view name) const {
  const auto it = ints_.find(name);
  return it == ints_.end() ? 0 : it->second;
}

void Animator::setBool(std::string_view name, bool value) {
  bools_[std::string(name)] = value;
}

bool Animator::getBool(std::string_view name) const {
  const auto it = bools_.find(name);
  return it == bools_.end() ? false : it->second;
}

void Animator::setTrigger(std::string_view name) {
  triggers_.emplace(name);
}

void Animator::resetTrigger(std::string_view name) {
  const auto it = triggers_.find(name);
  if (it != triggers_.end()) {
    triggers_.erase(it);
  }
}

bool Animator::hasTrigger(std::string_view name) const {
  return triggers_.find(name) != triggers_.end();
}

int Animator::findLayerIndex(std::string_view layerName) const {
  if (layers_.empty()) {
    return -1;
  }
  if (layerName.empty()) {
    return 0;
  }
  for (std::size_t i = 0; i < layers_.size(); ++i) {
    if (layers_[i].config.name == layerName) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int Animator::findStateIndex(const AnimatorLayer& layer, std::string_view stateName) {
  for (std::size_t i = 0; i < layer.states.size(); ++i) {
    if (layer.states[i].name == stateName) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool Animator::play(std::string_view stateName, std::string_view layerName, double blendDuration) {
  const int layerIdx = findLayerIndex(layerName);
  if (layerIdx < 0) {
    return false;
  }
  LayerRuntime& layer = layers_[static_cast<std::size_t>(layerIdx)];
  const int targetIdx = findStateIndex(layer.config, stateName);
  if (targetIdx < 0) {
    return false;
  }

  const double safeBlend = std::isfinite(blendDuration) ? std::max(0.0, blendDuration) : 0.0;
  if (safeBlend > 0.0 && layer.active.stateIndex >= 0 && layer.active.stateIndex != targetIdx) {
    layer.previous = layer.active;
    layer.blending = true;
    layer.blendElapsed = 0.0;
    layer.blendDuration = safeBlend;
  } else {
    layer.blending = false;
    layer.blendElapsed = 0.0;
    layer.blendDuration = 0.0;
  }

  layer.active.stateIndex = targetIdx;
  layer.active.time = 0.0;
  layer.active.startPending = true;
  layer.active.finished = false;
  return true;
}

double Animator::stateDuration(const AnimatorState& state) const {
  if (!state.blendTree.has_value()) {
    return state.clip != nullptr ? state.clip->effectiveDuration() : 0.0;
  }
  const BlendBracket bracket =
      ResolveBlendBracket(*state.blendTree, getFloat(state.blendTree->parameter));
  const double durA = bracket.first != nullptr ? bracket.first->effectiveDuration() : 0.0;
  if (bracket.second == nullptr) {
    return durA;
  }
  const double durB = bracket.second->effectiveDuration();
  return durA + (durB - durA) * bracket.weight;
}

bool Animator::stateLoops(const AnimatorState& state) const {
  if (state.blendTree.has_value()) {
    return state.loop;
  }
  return state.clip != nullptr && state.clip->loop;
}

bool Animator::evaluateCondition(const TransitionCondition& condition) const {
  if (condition.op == ConditionOp::Trigger) {
    return hasTrigger(condition.parameter);
  }
  double value = 0.0;
  if (const auto it = floats_.find(condition.parameter); it != floats_.end()) {
    value = it->second;
  } else if (const auto intIt = ints_.find(condition.parameter); intIt != ints_.end()) {
    value = static_cast<double>(intIt->second);
  } else if (const auto boolIt = bools_.find(condition.parameter); boolIt != bools_.end()) {
    value = boolIt->second ? 1.0 : 0.0;
  }
  return CompareNumeric(value, condition.op, condition.threshold);
}

bool Animator::evaluateTransition(const LayerRuntime& layer,
                                  const AnimatorTransition& transition) const {
  if (layer.active.stateIndex < 0) {
    return false;
  }
  const AnimatorState& activeState =
      layer.config.states[static_cast<std::size_t>(layer.active.stateIndex)];
  if ((!transition.fromState.empty() && transition.fromState != activeState.name) ||
      transition.toState == activeState.name ||
      findStateIndex(layer.config, transition.toState) < 0) {
    return false;
  }

  if (transition.hasExitTime) {
    const double duration = stateDuration(activeState);
    if (duration > 0.0 && !layer.active.finished &&
        (layer.active.time / duration) + kEpsilon < transition.exitTime) {
      return false;
    }
  } else if (transition.conditions.empty()) {
    return false;
  }

  return std::all_of(transition.conditions.begin(), transition.conditions.end(),
                     [this](const TransitionCondition& c) { return evaluateCondition(c); });
}

void Animator::consumeTransitionTriggers(const AnimatorTransition& transition) {
  for (const TransitionCondition& cond : transition.conditions) {
    if (cond.op == ConditionOp::Trigger) {
      resetTrigger(cond.parameter);
    }
  }
}

void Animator::advancePlayback(const AnimatorLayer& layer, StatePlayback& playback, double dt,
                               bool emitEvents, std::vector<FiredEvent>& firedEvents) const {
  if (playback.stateIndex < 0 || playback.finished) {
    return;
  }
  const AnimatorState& state = layer.states[static_cast<std::size_t>(playback.stateIndex)];
  const double speed = std::isfinite(state.speed) ? std::max(0.0, state.speed) : 1.0;
  const double step = dt * speed;
  const Clip* eventClip =
      emitEvents
          ? (state.blendTree.has_value()
                 ? DominantClipForBlendTree(*state.blendTree, getFloat(state.blendTree->parameter))
                 : state.clip)
          : nullptr;

  const double duration = stateDuration(state);
  const bool loop = stateLoops(state);
  const bool includeFrom = playback.startPending;
  playback.startPending = false;

  if (duration <= 0.0) {
    EmitClipEvents(layer, state, eventClip, 0.0, 0.0, includeFrom, firedEvents);
    playback.finished = !loop;
    return;
  }

  if (!loop) {
    const double target = playback.time + step;
    const double endTime = std::min(target, duration);
    EmitClipEvents(layer, state, eventClip, playback.time, endTime, includeFrom, firedEvents);
    playback.time = endTime;
    playback.finished = (target >= duration);
    return;
  }

  AdvanceLoopingTime(layer, state, eventClip, duration, step, includeFrom, playback.time,
                     firedEvents);
}

void Animator::advance(double dt, std::vector<FiredEvent>& firedEvents) {
  const double safeDt = std::isfinite(dt) ? std::max(0.0, dt) : 0.0;

  for (LayerRuntime& layer : layers_) {
    if (layer.active.stateIndex < 0) {
      continue;
    }

    auto tryTransition = [&]() -> bool {
      for (const AnimatorTransition& transition : layer.config.transitions) {
        if (evaluateTransition(layer, transition)) {
          const int nextIdx = findStateIndex(layer.config, transition.toState);
          consumeTransitionTriggers(transition);
          const double blendDur = std::isfinite(transition.blendDuration)
                                      ? std::max(0.0, transition.blendDuration)
                                      : 0.0;
          if (blendDur > 0.0) {
            layer.previous = layer.active;
            layer.blending = true;
            layer.blendElapsed = 0.0;
            layer.blendDuration = blendDur;
          } else {
            layer.blending = false;
            layer.blendElapsed = 0.0;
            layer.blendDuration = 0.0;
          }
          layer.active.stateIndex = nextIdx;
          layer.active.time = 0.0;
          layer.active.startPending = true;
          layer.active.finished = false;
          return true;
        }
      }
      return false;
    };

    tryTransition();
    advancePlayback(layer.config, layer.active, safeDt, /*emitEvents=*/true, firedEvents);
    if (layer.blending) {
      advancePlayback(layer.config, layer.previous, safeDt, /*emitEvents=*/false, firedEvents);
      layer.blendElapsed += safeDt;
      if (layer.blendElapsed >= layer.blendDuration) {
        layer.blending = false;
        layer.blendElapsed = 0.0;
        layer.blendDuration = 0.0;
      }
    }
    if (tryTransition()) {
      advancePlayback(layer.config, layer.active, 0.0, /*emitEvents=*/true, firedEvents);
    }
  }
}

ClipSample Animator::sampleState(const AnimatorState& state, double time) const {
  if (!state.blendTree.has_value()) {
    return state.clip != nullptr ? state.clip->sample(time) : ClipSample{};
  }
  const BlendBracket bracket =
      ResolveBlendBracket(*state.blendTree, getFloat(state.blendTree->parameter));
  if (bracket.first == nullptr) {
    return {};
  }
  const double stateDur = stateDuration(state);
  const double normalizedTime = stateDur > kEpsilon ? (time / stateDur) : 0.0;
  const ClipSample sampleA =
      bracket.first->sample(normalizedTime * bracket.first->effectiveDuration());
  if (bracket.second == nullptr) {
    return sampleA;
  }
  const ClipSample sampleB =
      bracket.second->sample(normalizedTime * bracket.second->effectiveDuration());
  return BlendClipSamples(sampleA, sampleB, bracket.weight);
}

ClipSample Animator::sampleLayer(const LayerRuntime& layer) const {
  if (layer.active.stateIndex < 0) {
    return {};
  }
  const ClipSample activeSample = sampleState(
      layer.config.states[static_cast<std::size_t>(layer.active.stateIndex)], layer.active.time);
  if (!layer.blending || layer.previous.stateIndex < 0 || layer.blendDuration <= kEpsilon) {
    return activeSample;
  }
  const ClipSample previousSample =
      sampleState(layer.config.states[static_cast<std::size_t>(layer.previous.stateIndex)],
                  layer.previous.time);
  const double blendWeight = std::clamp(layer.blendElapsed / layer.blendDuration, 0.0, 1.0);
  return BlendClipSamples(previousSample, activeSample, blendWeight);
}

ClipSample Animator::sample() const {
  ClipSample combined;
  for (std::size_t i = 0; i < layers_.size(); ++i) {
    const LayerRuntime& layer = layers_[i];
    if (layer.config.weight <= 0.0 || layer.active.stateIndex < 0) {
      continue;
    }
    const ClipSample layerSample = sampleLayer(layer);
    const std::set<std::string, std::less<>>* maskPtr =
        layer.config.mask.allowAll ? nullptr : &layer.config.mask.targets;
    if (i == 0u && layer.config.blendMode == LayerBlendMode::Override &&
        layer.config.weight >= 1.0 - kEpsilon && maskPtr == nullptr) {
      combined = layerSample;
    } else if (layer.config.blendMode == LayerBlendMode::Additive) {
      combined = AddClipSamples(combined, layerSample, layer.config.weight, maskPtr);
    } else {
      combined = BlendClipSamples(combined, layerSample, layer.config.weight, maskPtr);
    }
  }
  return combined;
}

std::string Animator::currentState(std::string_view layerName) const {
  const int index = findLayerIndex(layerName);
  if (index < 0) {
    return {};
  }
  const LayerRuntime& layer = layers_[static_cast<std::size_t>(index)];
  if (layer.active.stateIndex < 0) {
    return {};
  }
  return layer.config.states[static_cast<std::size_t>(layer.active.stateIndex)].name;
}

double Animator::currentStateTime(std::string_view layerName) const {
  const int index = findLayerIndex(layerName);
  if (index < 0) {
    return 0.0;
  }
  return layers_[static_cast<std::size_t>(index)].active.time;
}

bool Animator::isTransitioning(std::string_view layerName) const {
  const int index = findLayerIndex(layerName);
  if (index < 0) {
    return false;
  }
  return layers_[static_cast<std::size_t>(index)].blending;
}

}  // namespace donner::engine
