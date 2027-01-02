#include "donner/engine/core/InputMap.h"

#include <gtest/gtest.h>

#include "donner/engine/core/InputRecording.h"

namespace donner::engine {

TEST(InputMapTest, KeyBindingDrivesAction) {
  InputMap input;
  ASSERT_TRUE(input.bind("jump", InputSource::FromKey(Key::Space)));
  const ActionId jump = *input.find("jump");
  InputState state;

  state.update(input.sample());
  EXPECT_FALSE(state.pressed(jump));

  input.handleEvent(InputEvent::KeyDown(Key::Space));
  state.update(input.sample());
  EXPECT_TRUE(state.pressed(jump));
  EXPECT_TRUE(state.justPressed(jump));

  state.update(input.sample());
  EXPECT_TRUE(state.pressed(jump));
  EXPECT_FALSE(state.justPressed(jump));

  input.handleEvent(InputEvent::KeyUp(Key::Space));
  state.update(input.sample());
  EXPECT_FALSE(state.pressed(jump));
  EXPECT_TRUE(state.justReleased(jump));
}

TEST(InputMapTest, TapBetweenStepsStillCounts) {
  InputMap input;
  input.bind("fire", InputSource::FromPointer(PointerButton::Primary));
  input.handleEvent(InputEvent::Pointer(PointerButton::Primary, true, Vector2d(3, 4)));
  input.handleEvent(InputEvent::Pointer(PointerButton::Primary, false, Vector2d(3, 4)));
  ActionFrame frame = input.sample();
  EXPECT_EQ(frame.values[0], 1.0f);
  EXPECT_TRUE(frame.pointerValid);
  EXPECT_EQ(frame.pointer, Vector2d(3, 4));
  frame = input.sample();
  EXPECT_EQ(frame.values[0], 0.0f);
}

TEST(InputMapTest, SeveralBindingsTakeTheLargestValue) {
  InputMap input;
  input.bind("right", InputSource::FromKey(Key::D));
  input.bind("right", InputSource::FromGamepadAxis(GamepadAxis::LeftX, 1.0f));
  input.bind("left", InputSource::FromGamepadAxis(GamepadAxis::LeftX, -1.0f));
  input.handleEvent(InputEvent::GamepadAxisEvent(0, GamepadAxis::LeftX, 0.6f));
  ActionFrame frame = input.sample();
  EXPECT_FLOAT_EQ(frame.values[*input.find("right")], 0.6f);
  EXPECT_FLOAT_EQ(frame.values[*input.find("left")], 0.0f);

  input.handleEvent(InputEvent::KeyDown(Key::D));
  frame = input.sample();
  EXPECT_FLOAT_EQ(frame.values[*input.find("right")], 1.0f);

  input.handleEvent(InputEvent::GamepadAxisEvent(0, GamepadAxis::LeftX, -0.1f));
  input.handleEvent(InputEvent::KeyUp(Key::D));
  frame = input.sample();
  // Inside the dead zone.
  EXPECT_FLOAT_EQ(frame.values[*input.find("left")], 0.0f);
}

TEST(InputMapTest, GamepadIndexFilter) {
  InputMap input;
  input.bind("p2", InputSource::FromGamepadButton(GamepadButton::South, 1));
  input.bind("any", InputSource::FromGamepadButton(GamepadButton::South));
  input.handleEvent(InputEvent::GamepadButtonEvent(0, GamepadButton::South, true));
  ActionFrame frame = input.sample();
  EXPECT_EQ(frame.values[*input.find("p2")], 0.0f);
  EXPECT_EQ(frame.values[*input.find("any")], 1.0f);
  input.handleEvent(InputEvent::GamepadButtonEvent(1, GamepadButton::South, true));
  frame = input.sample();
  EXPECT_EQ(frame.values[*input.find("p2")], 1.0f);
}

TEST(InputMapTest, TouchTracksPrimaryFinger) {
  InputMap input;
  input.bind("touch", InputSource::AnyTouch());
  input.handleEvent(InputEvent::Touch(7, true, Vector2d(1, 1)));
  input.handleEvent(InputEvent::Touch(8, true, Vector2d(9, 9)));
  ActionFrame frame = input.sample();
  EXPECT_EQ(frame.values[0], 1.0f);
  EXPECT_EQ(frame.pointer, Vector2d(1, 1));
  input.handleEvent(InputEvent::Touch(7, true, Vector2d(2, 2)));
  input.handleEvent(InputEvent::Touch(7, false, Vector2d(2, 2)));
  frame = input.sample();
  EXPECT_EQ(frame.values[0], 1.0f);
  EXPECT_EQ(frame.pointer, Vector2d(2, 2));
  input.handleEvent(InputEvent::Touch(8, false, Vector2d(9, 9)));
  frame = input.sample();
  EXPECT_EQ(frame.values[0], 0.0f);
}

TEST(InputMapTest, RefusesBadBindingsAndIgnoresBadEvents) {
  InputMap input;
  EXPECT_FALSE(input.bind("", InputSource::FromKey(Key::A)));
  EXPECT_FALSE(input.bind(std::string(100, 'x'), InputSource::FromKey(Key::A)));
  EXPECT_FALSE(input.bind("a", InputSource::FromKey(Key::Unknown)));
  EXPECT_FALSE(input.bind("a", InputSource{InputKind::Key, 9999}));
  EXPECT_FALSE(input.bind("a", InputSource::FromGamepadButton(GamepadButton::South, 50)));
  InputSource badDeadZone = InputSource::FromGamepadAxis(GamepadAxis::LeftY);
  badDeadZone.deadZone = 2.0f;
  EXPECT_FALSE(input.bind("a", badDeadZone));

  ASSERT_TRUE(input.bind("a", InputSource::FromKey(Key::A)));
  EXPECT_TRUE(input.bind("a", InputSource::FromKey(Key::A)));
  EXPECT_EQ(input.bindings(*input.find("a")).size(), 1u);

  input.handleEvent(InputEvent{InputKind::Key, 9999, 0, 0, 1.0f});
  input.handleEvent(InputEvent::GamepadButtonEvent(100, GamepadButton::South, true));
  input.handleEvent(InputEvent::GamepadAxisEvent(-3, GamepadAxis::LeftX, 1.0f));
  EXPECT_EQ(input.sample().values[0], 0.0f);
}

TEST(InputMapTest, ActionAndBindingLimits) {
  InputMap input;
  for (size_t i = 0; i < InputMap::kMaxActions; ++i) {
    ASSERT_TRUE(input.addAction("action" + std::to_string(i)).has_value());
  }
  EXPECT_FALSE(input.addAction("one-more").has_value());
  EXPECT_EQ(input.addAction("action0"), ActionId{0});

  for (uint16_t key = 1; key <= InputMap::kMaxBindingsPerAction; ++key) {
    ASSERT_TRUE(input.bind("action1", InputSource{InputKind::Key, key}));
  }
  EXPECT_FALSE(input.bind("action1", InputSource::FromKey(Key::Z)));
  input.clearBindings("action1");
  EXPECT_TRUE(input.bindings(1).empty());
}

TEST(InputMapTest, ReleaseAll) {
  InputMap input;
  input.bind("a", InputSource::FromKey(Key::A));
  input.handleEvent(InputEvent::KeyDown(Key::A));
  input.sample();
  input.releaseAll();
  EXPECT_EQ(input.sample().values[0], 0.0f);
}

TEST(InputRecordingTest, RoundTrips) {
  InputRecording recording({"left", "right"});
  ActionFrame frame;
  frame.values = {1.0f, 0.25f};
  frame.pointer = Vector2d(-1.5, 2.25);
  frame.pointerValid = true;
  ASSERT_TRUE(recording.append(frame));
  ASSERT_TRUE(recording.append(ActionFrame{{0.0f}, Vector2d(), false}));

  const std::string bytes = recording.serialize();
  ParseResult<InputRecording> decoded = InputRecording::Deserialize(bytes);
  ASSERT_FALSE(decoded.hasError()) << decoded.error();
  EXPECT_EQ(decoded.result(), recording);
  EXPECT_EQ(decoded.result().frame(1).values, (std::vector<float>{0.0f, 0.0f}));
  EXPECT_EQ(decoded.result().frame(99).values.size(), 2u);
}

TEST(InputRecordingTest, RefusesMalformedInput) {
  InputRecording recording({"a"});
  recording.append(ActionFrame{{1.0f}, Vector2d(), false});
  const std::string good = recording.serialize();

  EXPECT_TRUE(InputRecording::Deserialize("").hasError());
  EXPECT_TRUE(InputRecording::Deserialize("XXXX").hasError());
  EXPECT_TRUE(InputRecording::Deserialize(good.substr(0, good.size() - 1)).hasError());
  EXPECT_TRUE(InputRecording::Deserialize(good + "x").hasError());

  std::string badVersion = good;
  badVersion[4] = 9;
  EXPECT_TRUE(InputRecording::Deserialize(badVersion).hasError());

  // A frame count far larger than the data must be refused before memory is reserved.
  std::string hugeCount = good;
  const size_t countOffset = 4 + 4 + 4 + 2 + 1;
  for (size_t i = 0; i < 8; ++i) {
    hugeCount[countOffset + i] = static_cast<char>(0xff);
  }
  EXPECT_TRUE(InputRecording::Deserialize(hugeCount).hasError());

  std::string badFlag = good;
  badFlag[countOffset + 8] = 5;
  EXPECT_TRUE(InputRecording::Deserialize(badFlag).hasError());

  std::string nanValue = good;
  nanValue.replace(nanValue.size() - 4, 4, std::string("\x00\x00\xc0\x7f", 4));
  EXPECT_TRUE(InputRecording::Deserialize(nanValue).hasError());
}

}  // namespace donner::engine
