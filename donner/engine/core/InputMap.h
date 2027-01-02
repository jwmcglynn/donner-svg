#pragma once
/// @file
/// Named input actions bound to keys, pointer buttons, touches and gamepads.

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"

namespace donner::engine {

/// Keyboard keys, independent of any platform's key codes.
enum class Key : uint16_t {
  Unknown = 0,
  A,
  B,
  C,
  D,
  E,
  F,
  G,
  H,
  I,
  J,
  K,
  L,
  M,
  N,
  O,
  P,
  Q,
  R,
  S,
  T,
  U,
  V,
  W,
  X,
  Y,
  Z,
  Digit0,
  Digit1,
  Digit2,
  Digit3,
  Digit4,
  Digit5,
  Digit6,
  Digit7,
  Digit8,
  Digit9,
  Space,
  Enter,
  Escape,
  Tab,
  Backspace,
  Delete,
  Left,
  Right,
  Up,
  Down,
  LeftShift,
  RightShift,
  LeftControl,
  RightControl,
  LeftAlt,
  RightAlt,
  LeftSuper,
  RightSuper,
  F1,
  F2,
  F3,
  F4,
  F5,
  F6,
  F7,
  F8,
  F9,
  F10,
  F11,
  F12,
  Count,  //!< Number of keys, not a key.
};

/// Mouse or pen buttons.
enum class PointerButton : uint8_t {
  Primary,    //!< Left mouse button, pen tip.
  Secondary,  //!< Right mouse button.
  Middle,     //!< Middle mouse button.
  Count,      //!< Number of buttons, not a button.
};

/// Gamepad buttons, named by position (south is A on Xbox-style pads).
enum class GamepadButton : uint8_t {
  South,
  East,
  West,
  North,
  LeftShoulder,
  RightShoulder,
  Back,
  Start,
  Guide,
  LeftStick,
  RightStick,
  DpadUp,
  DpadDown,
  DpadLeft,
  DpadRight,
  Count,  //!< Number of buttons, not a button.
};

/// Gamepad axes. Sticks report `[-1, 1]` with +y down; triggers report `[0, 1]`.
enum class GamepadAxis : uint8_t {
  LeftX,
  LeftY,
  RightX,
  RightY,
  LeftTrigger,
  RightTrigger,
  Count,  //!< Number of axes, not an axis.
};

/// Kind of physical input.
enum class InputKind : uint8_t {
  Key,            //!< A keyboard key.
  PointerButton,  //!< A mouse or pen button.
  Touch,          //!< A finger on a touch screen.
  GamepadButton,  //!< A gamepad button.
  GamepadAxis,    //!< A gamepad axis.
};

/// Output as the enumerator name.
std::ostream& operator<<(std::ostream& os, InputKind kind);

/// One physical input that drives an action.
struct InputSource {
  InputKind kind = InputKind::Key;  //!< Kind of input.
  uint16_t code = 0;                //!< Key, button or axis enumerator; ignored for touch.
  int8_t gamepad = -1;              //!< Gamepad index, or -1 for any gamepad.
  /// For axes: the action value is `axis * axisScale`, negative results count as zero. Use -1 to
  /// bind the negative half of an axis.
  float axisScale = 1.0f;
  /// For axes: smaller magnitudes count as zero.
  float deadZone = 0.2f;

  /// A keyboard key.
  static InputSource FromKey(Key key) { return {InputKind::Key, static_cast<uint16_t>(key)}; }
  /// A pointer button.
  static InputSource FromPointer(PointerButton button) {
    return {InputKind::PointerButton, static_cast<uint16_t>(button)};
  }
  /// Any finger touching the screen.
  static InputSource AnyTouch() { return {InputKind::Touch, 0}; }
  /// A gamepad button, on gamepad \p pad or any gamepad.
  static InputSource FromGamepadButton(GamepadButton button, int8_t pad = -1) {
    return {InputKind::GamepadButton, static_cast<uint16_t>(button), pad};
  }
  /// One direction of a gamepad axis.
  static InputSource FromGamepadAxis(GamepadAxis axis, float scale = 1.0f, int8_t pad = -1) {
    return {InputKind::GamepadAxis, static_cast<uint16_t>(axis), pad, scale};
  }

  /// Equality.
  bool operator==(const InputSource&) const = default;
};

/// A platform input event, translated by the platform layer.
struct InputEvent {
  InputKind kind = InputKind::Key;  //!< Kind of input.
  uint16_t code = 0;                //!< Key, button or axis enumerator.
  int8_t gamepad = 0;               //!< Gamepad index for gamepad events.
  int32_t touchId = 0;              //!< Finger ID for touch events.
  /// 1 or 0 for buttons, keys and touches (down or up); the axis position for axes.
  float value = 0.0f;
  /// Pointer or touch position in game coordinates, when \ref hasPosition is set.
  Vector2d position = Vector2d::Zero();
  bool hasPosition = false;  //!< True if \ref position is meaningful.

  /// A key went down.
  static InputEvent KeyDown(Key key) {
    return {InputKind::Key, static_cast<uint16_t>(key), 0, 0, 1};
  }
  /// A key went up.
  static InputEvent KeyUp(Key key) { return {InputKind::Key, static_cast<uint16_t>(key), 0, 0, 0}; }
  /// A pointer button changed; \p down is its new state.
  static InputEvent Pointer(PointerButton button, bool down, Vector2d position) {
    return {InputKind::PointerButton,
            static_cast<uint16_t>(button),
            0,
            0,
            down ? 1.0f : 0.0f,
            position,
            true};
  }
  /// The pointer moved without a button change.
  static InputEvent PointerMove(Vector2d position) {
    return {InputKind::PointerButton,
            static_cast<uint16_t>(PointerButton::Count),
            0,
            0,
            0,
            position,
            true};
  }
  /// A finger went down, moved (\p down true) or went up (\p down false).
  static InputEvent Touch(int32_t id, bool down, Vector2d position) {
    return {InputKind::Touch, 0, 0, id, down ? 1.0f : 0.0f, position, true};
  }
  /// A gamepad button changed.
  static InputEvent GamepadButtonEvent(int8_t pad, GamepadButton button, bool down) {
    return {InputKind::GamepadButton, static_cast<uint16_t>(button), pad, 0, down ? 1.0f : 0.0f};
  }
  /// A gamepad axis moved.
  static InputEvent GamepadAxisEvent(int8_t pad, GamepadAxis axis, float value) {
    return {InputKind::GamepadAxis, static_cast<uint16_t>(axis), pad, 0, value};
  }
};

/// Index of an action in its \ref InputMap, in the order actions were added.
using ActionId = uint16_t;

/**
 * The action values for one simulation step. This, not raw events, is what the simulation reads
 * and what recordings store, so replays do not depend on key bindings.
 */
struct ActionFrame {
  /// One value per action, indexed by \ref ActionId: 0 or 1 for buttons, `[0, 1]` for axes.
  std::vector<float> values;
  /// Last pointer or primary touch position, when \ref pointerValid.
  Vector2d pointer = Vector2d::Zero();
  bool pointerValid = false;  //!< True once the pointer or a touch has reported a position.

  /// Equality.
  bool operator==(const ActionFrame&) const = default;
};

/**
 * Maps physical inputs to named actions.
 *
 * Feed platform events with \ref handleEvent at any time; call \ref sample once per simulation
 * step. A press and release that both happen between two samples still counts as pressed for one
 * step.
 *
 * ```
 * InputMap input;
 * input.bind("jump", InputSource::FromKey(Key::Space));
 * input.bind("jump", InputSource::FromGamepadButton(GamepadButton::South));
 * const ActionId jump = *input.find("jump");
 * // Per step:
 * state.update(input.sample());
 * if (state.justPressed(jump)) { ... }
 * ```
 */
class InputMap {
public:
  /// Most actions in one map.
  static constexpr size_t kMaxActions = 256;
  /// Most bindings of one action.
  static constexpr size_t kMaxBindingsPerAction = 16;
  /// Longest action name.
  static constexpr size_t kMaxNameLength = 64;
  /// Highest gamepad index tracked.
  static constexpr int kMaxGamepads = 8;
  /// Most fingers tracked at once.
  static constexpr size_t kMaxTouches = 10;

  /**
   * Adds an action, or returns the existing one with this name.
   *
   * @param name Non-empty name of at most \ref kMaxNameLength bytes.
   * @return The action, or `std::nullopt` if the name is invalid or \ref kMaxActions is reached.
   */
  std::optional<ActionId> addAction(std::string_view name);

  /**
   * Binds an input to an action, adding the action if needed. Binding the same input twice has no
   * further effect.
   *
   * @return False if the action cannot be added, the source is out of range, or the action has
   *   \ref kMaxBindingsPerAction bindings.
   */
  bool bind(std::string_view action, const InputSource& source);

  /// Removes every binding of an action; the action itself stays so IDs remain valid.
  void clearBindings(std::string_view action);

  /// Finds an action by name.
  std::optional<ActionId> find(std::string_view name) const;

  /// Action names indexed by \ref ActionId.
  const std::vector<std::string>& actionNames() const UTILS_LIFETIME_BOUND { return names_; }

  /// Bindings of an action, empty for an unknown ID.
  const std::vector<InputSource>& bindings(ActionId action) const UTILS_LIFETIME_BOUND;

  /// Records a platform event. Out-of-range codes are ignored.
  void handleEvent(const InputEvent& event);

  /// Releases every key, button and touch, for example when the window loses focus.
  void releaseAll();

  /// Returns the action values for the next step and clears presses that already ended.
  ActionFrame sample();

private:
  float sourceValue(const InputSource& source) const;

  std::vector<std::string> names_;
  std::vector<std::vector<InputSource>> bindings_;
  std::vector<uint8_t> keys_ = std::vector<uint8_t>(static_cast<size_t>(Key::Count), 0);
  std::vector<uint8_t> keyLatched_ = std::vector<uint8_t>(static_cast<size_t>(Key::Count), 0);
  uint8_t pointerButtons_ = 0;
  uint8_t pointerLatched_ = 0;
  std::vector<int32_t> touches_;
  bool touchLatched_ = false;
  std::vector<uint32_t> padButtons_ = std::vector<uint32_t>(kMaxGamepads, 0);
  std::vector<uint32_t> padLatched_ = std::vector<uint32_t>(kMaxGamepads, 0);
  std::vector<float> padAxes_ =
      std::vector<float>(kMaxGamepads * static_cast<size_t>(GamepadAxis::Count), 0.0f);
  Vector2d pointer_ = Vector2d::Zero();
  bool pointerValid_ = false;
};

/**
 * Action state as seen by one simulation step: current values plus edges relative to the
 * previous step.
 */
class InputState {
public:
  /// Advances to the next step's frame.
  void update(ActionFrame frame);

  /// True while the action's value is at least 0.5.
  bool pressed(ActionId action) const;
  /// True on the first step the action is pressed.
  bool justPressed(ActionId action) const;
  /// True on the first step the action is no longer pressed.
  bool justReleased(ActionId action) const;
  /// The action's value, 0 for an unknown action.
  float value(ActionId action) const;
  /// The current frame.
  const ActionFrame& frame() const UTILS_LIFETIME_BOUND { return current_; }

private:
  ActionFrame previous_;
  ActionFrame current_;
};

}  // namespace donner::engine
