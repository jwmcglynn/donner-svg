#include "donner/engine/core/InputMap.h"

#include <algorithm>
#include <cmath>

namespace donner::engine {
namespace {

const std::vector<InputSource> kNoBindings;

constexpr size_t kAxisCount = static_cast<size_t>(GamepadAxis::Count);

bool ValidPad(int pad) {
  return pad >= 0 && pad < InputMap::kMaxGamepads;
}

bool ValidSource(const InputSource& source) {
  if (source.gamepad < -1 || source.gamepad >= InputMap::kMaxGamepads) {
    return false;
  }
  if (!std::isfinite(source.axisScale) || !std::isfinite(source.deadZone) ||
      source.deadZone < 0.0f || source.deadZone >= 1.0f) {
    return false;
  }
  switch (source.kind) {
    case InputKind::Key: return source.code != 0 && source.code < static_cast<uint16_t>(Key::Count);
    case InputKind::PointerButton: return source.code < static_cast<uint16_t>(PointerButton::Count);
    case InputKind::Touch: return true;
    case InputKind::GamepadButton: return source.code < static_cast<uint16_t>(GamepadButton::Count);
    case InputKind::GamepadAxis: return source.code < static_cast<uint16_t>(GamepadAxis::Count);
  }
  return false;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, InputKind kind) {
  switch (kind) {
    case InputKind::Key: return os << "Key";
    case InputKind::PointerButton: return os << "PointerButton";
    case InputKind::Touch: return os << "Touch";
    case InputKind::GamepadButton: return os << "GamepadButton";
    case InputKind::GamepadAxis: return os << "GamepadAxis";
  }
  return os << "Unknown";
}

std::optional<ActionId> InputMap::addAction(std::string_view name) {
  if (std::optional<ActionId> existing = find(name)) {
    return existing;
  }
  if (name.empty() || name.size() > kMaxNameLength || names_.size() >= kMaxActions) {
    return std::nullopt;
  }
  names_.emplace_back(name);
  bindings_.emplace_back();
  return static_cast<ActionId>(names_.size() - 1);
}

bool InputMap::bind(std::string_view action, const InputSource& source) {
  if (!ValidSource(source)) {
    return false;
  }
  const std::optional<ActionId> id = addAction(action);
  if (!id.has_value()) {
    return false;
  }
  InputSource normalized = source;
  if (normalized.kind == InputKind::Touch) {
    normalized.code = 0;
  }
  std::vector<InputSource>& list = bindings_[*id];
  if (std::find(list.begin(), list.end(), normalized) != list.end()) {
    return true;
  }
  if (list.size() >= kMaxBindingsPerAction) {
    return false;
  }
  list.push_back(normalized);
  return true;
}

void InputMap::clearBindings(std::string_view action) {
  if (std::optional<ActionId> id = find(action)) {
    bindings_[*id].clear();
  }
}

std::optional<ActionId> InputMap::find(std::string_view name) const {
  for (size_t i = 0; i < names_.size(); ++i) {
    if (names_[i] == name) {
      return static_cast<ActionId>(i);
    }
  }
  return std::nullopt;
}

const std::vector<InputSource>& InputMap::bindings(ActionId action) const {
  if (action >= bindings_.size()) {
    return kNoBindings;
  }
  return bindings_[action];
}

void InputMap::handleEvent(const InputEvent& event) {
  const bool down = event.value >= 0.5f;
  switch (event.kind) {
    case InputKind::Key: {
      if (event.code == 0 || event.code >= static_cast<uint16_t>(Key::Count)) {
        return;
      }
      keys_[event.code] = down ? 1 : 0;
      if (down) {
        keyLatched_[event.code] = 1;
      }
      return;
    }
    case InputKind::PointerButton: {
      if (event.hasPosition && std::isfinite(event.position.x) && std::isfinite(event.position.y)) {
        pointer_ = event.position;
        pointerValid_ = true;
      }
      if (event.code >= static_cast<uint16_t>(PointerButton::Count)) {
        return;
      }
      const uint8_t bit = static_cast<uint8_t>(1u << event.code);
      if (down) {
        pointerButtons_ |= bit;
        pointerLatched_ |= bit;
      } else {
        pointerButtons_ &= static_cast<uint8_t>(~bit);
      }
      return;
    }
    case InputKind::Touch: {
      const auto it = std::find(touches_.begin(), touches_.end(), event.touchId);
      if (down) {
        if (it == touches_.end()) {
          if (touches_.size() >= kMaxTouches) {
            return;
          }
          touches_.push_back(event.touchId);
          touchLatched_ = true;
        }
        const bool primary = touches_.front() == event.touchId;
        if (primary && event.hasPosition && std::isfinite(event.position.x) &&
            std::isfinite(event.position.y)) {
          pointer_ = event.position;
          pointerValid_ = true;
        }
      } else if (it != touches_.end()) {
        touches_.erase(it);
      }
      return;
    }
    case InputKind::GamepadButton: {
      if (!ValidPad(event.gamepad) || event.code >= static_cast<uint16_t>(GamepadButton::Count)) {
        return;
      }
      const uint32_t bit = 1u << event.code;
      if (down) {
        padButtons_[event.gamepad] |= bit;
        padLatched_[event.gamepad] |= bit;
      } else {
        padButtons_[event.gamepad] &= ~bit;
      }
      return;
    }
    case InputKind::GamepadAxis: {
      if (!ValidPad(event.gamepad) || event.code >= kAxisCount || !std::isfinite(event.value)) {
        return;
      }
      padAxes_[event.gamepad * kAxisCount + event.code] = std::clamp(event.value, -1.0f, 1.0f);
      return;
    }
  }
}

void InputMap::releaseAll() {
  std::fill(keys_.begin(), keys_.end(), 0);
  pointerButtons_ = 0;
  touches_.clear();
  std::fill(padButtons_.begin(), padButtons_.end(), 0);
  std::fill(padAxes_.begin(), padAxes_.end(), 0.0f);
}

float InputMap::sourceValue(const InputSource& source) const {
  switch (source.kind) {
    case InputKind::Key:
      return (keys_[source.code] != 0 || keyLatched_[source.code] != 0) ? 1.0f : 0.0f;
    case InputKind::PointerButton: {
      const uint8_t bit = static_cast<uint8_t>(1u << source.code);
      return ((pointerButtons_ | pointerLatched_) & bit) != 0 ? 1.0f : 0.0f;
    }
    case InputKind::Touch: return (!touches_.empty() || touchLatched_) ? 1.0f : 0.0f;
    case InputKind::GamepadButton: {
      const uint32_t bit = 1u << source.code;
      for (int pad = 0; pad < kMaxGamepads; ++pad) {
        if (source.gamepad != -1 && source.gamepad != pad) {
          continue;
        }
        if (((padButtons_[pad] | padLatched_[pad]) & bit) != 0) {
          return 1.0f;
        }
      }
      return 0.0f;
    }
    case InputKind::GamepadAxis: {
      float best = 0.0f;
      for (int pad = 0; pad < kMaxGamepads; ++pad) {
        if (source.gamepad != -1 && source.gamepad != pad) {
          continue;
        }
        const float raw = padAxes_[pad * kAxisCount + source.code];
        if (std::fabs(raw) < source.deadZone) {
          continue;
        }
        best = std::max(best, std::clamp(raw * source.axisScale, 0.0f, 1.0f));
      }
      return best;
    }
  }
  return 0.0f;
}

ActionFrame InputMap::sample() {
  ActionFrame frame;
  frame.values.resize(names_.size(), 0.0f);
  for (size_t action = 0; action < names_.size(); ++action) {
    float value = 0.0f;
    for (const InputSource& source : bindings_[action]) {
      value = std::max(value, sourceValue(source));
    }
    frame.values[action] = value;
  }
  frame.pointer = pointer_;
  frame.pointerValid = pointerValid_;

  std::fill(keyLatched_.begin(), keyLatched_.end(), 0);
  pointerLatched_ = 0;
  touchLatched_ = false;
  std::fill(padLatched_.begin(), padLatched_.end(), 0);
  return frame;
}

void InputState::update(ActionFrame frame) {
  previous_ = std::move(current_);
  current_ = std::move(frame);
}

namespace {

float ValueIn(const ActionFrame& frame, ActionId action) {
  return action < frame.values.size() ? frame.values[action] : 0.0f;
}

}  // namespace

bool InputState::pressed(ActionId action) const {
  return ValueIn(current_, action) >= 0.5f;
}

bool InputState::justPressed(ActionId action) const {
  return ValueIn(current_, action) >= 0.5f && ValueIn(previous_, action) < 0.5f;
}

bool InputState::justReleased(ActionId action) const {
  return ValueIn(current_, action) < 0.5f && ValueIn(previous_, action) >= 0.5f;
}

float InputState::value(ActionId action) const {
  return ValueIn(current_, action);
}

}  // namespace donner::engine
