#include "donner/engine/anim/RigFormat.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>

#include "donner/base/MathUtils.h"

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::SizeIs;

constexpr std::string_view kSampleRigSvg = R"(
<svg xmlns="http://www.w3.org/2000/svg" xmlns:rig="urn:donner:anim:1" viewBox="0 0 120 120">
  <metadata>
    <rig:rig version="1">
      <rig:bone id="root" x="60" y="90" rotation="0" length="10"/>
      <rig:bone id="lower_arm" parent="upper_arm" x="20" y="0" rotation="0" length="20"/>
      <rig:bone id="upper_arm" parent="root" x="0" y="-30" rotation="0" length="20"/>
      <rig:ik id="arm_ik" upper="upper_arm" lower="lower_arm" target="90 60" bend="1" weight="1"/>
      <rig:slot name="hat" options="hat_a hat_b" default="hat_a"/>
      <rig:color-var name="primary" value="#3366cc"/>
      <rig:clip name="wave" duration="1.0" loop="true">
        <rig:track type="transform" target="upper_arm">
          <rig:key time="0" rotation="0" interp="linear"/>
          <rig:key time="0.5" rotation="-45" interp="linear"/>
          <rig:key time="1.0" rotation="0"/>
        </rig:track>
        <rig:event name="peak" time="0.5" x="80" y="40" payload="hi"/>
      </rig:clip>
    </rig:rig>
  </metadata>
  <rect id="torso_box" x="50" y="55" width="20" height="35" fill="#3366cc" rig:bone="root" rig:fill-var="primary"/>
  <path id="arm_path" d="M 60 60 C 70 60 75 60 80 60 C 85 60 95 60 100 60" fill="none" stroke="black" rig:skin="upper_arm lower_arm"/>
  <circle id="hat_a" cx="60" cy="30" r="8" fill="#e11d48" rig:bone="root"/>
  <rect id="hat_b" x="52" y="20" width="16" height="10" fill="#10b981" rig:bone="root"/>
</svg>
)";

TEST(RigFormatTest, LoadsSvgRigWithCustomNamespacePrefixAndInlineClip) {
  auto loaded = LoadRigFromSvg(kSampleRigSvg);
  ASSERT_TRUE(loaded.has_value()) << loaded.error();

  // Bones are topologically sorted even though lower_arm appeared before upper_arm in XML.
  EXPECT_THAT(loaded->skeleton.bones(), SizeIs(3));
  const int upperIdx = loaded->skeleton.findBoneIndex("upper_arm");
  const int lowerIdx = loaded->skeleton.findBoneIndex("lower_arm");
  ASSERT_GE(upperIdx, 0);
  ASSERT_GE(lowerIdx, 0);
  EXPECT_LT(upperIdx, lowerIdx);
  EXPECT_THAT(loaded->skeleton.rigidBindings(), SizeIs(3));
  EXPECT_THAT(loaded->skeleton.skinnedPathBindings(), SizeIs(1));
  EXPECT_THAT(loaded->skeleton.activeSlotOption("hat"), Eq("hat_a"));
  EXPECT_THAT(loaded->skeleton.colorVariable("primary"), Eq("#3366cc"));

  const Clip* wave = loaded->findClip("wave");
  ASSERT_NE(wave, nullptr);
  EXPECT_TRUE(wave->loop);
  EXPECT_THAT(wave->effectiveDuration(), DoubleNear(1.0, 1e-9));
  ASSERT_THAT(wave->events, SizeIs(1));
  EXPECT_THAT(wave->events[0].name, Eq("peak"));

  const ClipSample mid = wave->sample(0.5);
  EXPECT_THAT(mid.transforms.at("upper_arm").rotationRadians,
              DoubleNear(-MathConstants<double>::kPi / 4.0, 1e-6));
}

TEST(RigFormatTest, ParsesAndRoundTripsJsonClip) {
  constexpr std::string_view kClipJson = R"({
    "version": 1,
    "name": "jump",
    "duration": 0.5,
    "loop": false,
    "tracks": [
      {
        "type": "transform",
        "target": "root",
        "channel": "posY",
        "keys": [
          {"time": 0.0, "value": 0.0, "interp": "hermite", "inSlope": 0.0, "outSlope": -80.0},
          {"time": 0.5, "value": 0.0, "interp": "hermite", "inSlope": 80.0, "outSlope": 0.0}
        ]
      },
      {
        "type": "sprite",
        "target": "hat",
        "keys": [{"time": 0.0, "sprite": "hat_a"}, {"time": 0.25, "sprite": "hat_b"}]
      },
      {
        "type": "drawOrder",
        "keys": [{"time": 0.0, "order": ["torso_box", "arm_path"]}]
      }
    ],
    "events": [{"name": "liftoff", "time": 0.0, "x": 60, "y": 90, "payload": "go"}]
  })";

  auto clip = ParseClipFromJson(kClipJson);
  ASSERT_TRUE(clip.has_value()) << clip.error();
  EXPECT_THAT(clip->name, Eq("jump"));
  EXPECT_LT(clip->sample(0.25).transforms.at("root").position.y, -5.0);
  EXPECT_THAT(clip->sample(0.3).sprites.at("hat"), Eq("hat_b"));
  EXPECT_THAT(clip->sample(0.0).drawOrder, ElementsAre("torso_box", "arm_path"));

  const std::string serialized = SerializeClipToJson(*clip);
  auto roundTrip = ParseClipFromJson(serialized);
  ASSERT_TRUE(roundTrip.has_value()) << roundTrip.error();
  EXPECT_THAT(roundTrip->sample(0.25).transforms.at("root").position.y,
              DoubleNear(clip->sample(0.25).transforms.at("root").position.y, 1e-6));
  EXPECT_THAT(roundTrip->sample(0.3).sprites.at("hat"), Eq("hat_b"));
  EXPECT_THAT(roundTrip->sample(0.0).drawOrder, ElementsAre("torso_box", "arm_path"));
  ASSERT_THAT(roundTrip->events, SizeIs(1));
  EXPECT_THAT(roundTrip->events[0].name, Eq("liftoff"));
}

TEST(RigFormatTest, RejectsInvalidVersionCyclesUnknownRefsAndLimits) {
  // Wrong version.
  const std::string_view badVersion = R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:anim="urn:donner:anim:1">
      <metadata><anim:rig version="99"/></metadata>
    </svg>
  )";
  auto verRes = LoadRigFromSvg(badVersion);
  ASSERT_FALSE(verRes.has_value());
  EXPECT_THAT(verRes.error().code, Eq(AnimErrorCode::UnsupportedVersion));

  // Bone hierarchy cycle.
  const std::string_view cycleSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:anim="urn:donner:anim:1">
      <metadata><anim:rig version="1">
        <anim:bone id="a" parent="b" length="10"/>
        <anim:bone id="b" parent="a" length="10"/>
      </anim:rig></metadata>
    </svg>
  )";
  auto cycleRes = LoadRigFromSvg(cycleSvg);
  ASSERT_FALSE(cycleRes.has_value());
  EXPECT_THAT(cycleRes.error().code, Eq(AnimErrorCode::CycleDetected));

  // Unknown bone reference in attribute binding.
  const std::string_view unknownBone = R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:anim="urn:donner:anim:1">
      <metadata><anim:rig version="1">
        <anim:bone id="root" length="10"/>
      </anim:rig></metadata>
      <rect id="box" width="10" height="10" anim:bone="missing"/>
    </svg>
  )";
  auto refRes = LoadRigFromSvg(unknownBone);
  ASSERT_FALSE(refRes.has_value());
  EXPECT_THAT(refRes.error().code, Eq(AnimErrorCode::UnknownReference));

  // Input size limit enforced before parsing.
  AnimLimits tinyLimits;
  tinyLimits.maxInputBytes = 16u;
  auto sizeRes = LoadRigFromSvg(kSampleRigSvg, tinyLimits);
  ASSERT_FALSE(sizeRes.has_value());
  EXPECT_THAT(sizeRes.error().code, Eq(AnimErrorCode::InputTooLarge));

  // JSON depth limit enforced without recursion.
  AnimLimits depthLimits;
  depthLimits.maxJsonDepth = 2u;
  auto depthRes = ParseClipFromJson("[[[1]]]", depthLimits);
  ASSERT_FALSE(depthRes.has_value());
  EXPECT_THAT(depthRes.error().code, Eq(AnimErrorCode::LimitExceeded));

  // Bone limit enforced.
  AnimLimits boneLimits;
  boneLimits.maxBones = 1u;
  auto boneRes = LoadRigFromSvg(kSampleRigSvg, boneLimits);
  ASSERT_FALSE(boneRes.has_value());
  EXPECT_THAT(boneRes.error().code, Eq(AnimErrorCode::LimitExceeded));
}

}  // namespace
}  // namespace donner::engine
