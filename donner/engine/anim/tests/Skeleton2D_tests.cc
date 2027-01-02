#include "donner/engine/anim/Skeleton2D.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <string>

#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGPathElement.h"

namespace donner::engine {
namespace {

using ::testing::DoubleNear;
using ::testing::Eq;

TEST(Skeleton2DTest, HandCalculatedForwardKinematics) {
  Skeleton2D skel;
  const int root = skel.addBone(Bone{
      .id = "root",
      .parentIndex = -1,
      .restPosition = {10.0, 20.0},
      .restRotationRadians = 0.0,
      .length = 30.0,
  });
  const int child = skel.addBone(Bone{
      .id = "child",
      .parentIndex = root,
      .restPosition = {30.0, 0.0},
      .restRotationRadians = 0.0,
      .length = 20.0,
  });

  // Rotate root +90 deg (+Y is down in SVG), child +90 deg relative to root -> total 180 deg (-X).
  // Root head = (10, 20), root tip / child head = (10, 50), child tip = (-10, 50).
  skel.bonePose(root).rotationRadians = MathConstants<double>::kHalfPi;
  skel.bonePose(child).rotationRadians = MathConstants<double>::kHalfPi;
  skel.evaluateWorldPoses();

  EXPECT_THAT(skel.worldPose(root).headPosition.x, DoubleNear(10.0, 1e-6));
  EXPECT_THAT(skel.worldPose(root).headPosition.y, DoubleNear(20.0, 1e-6));
  EXPECT_THAT(skel.worldPose(root).tipPosition.x, DoubleNear(10.0, 1e-6));
  EXPECT_THAT(skel.worldPose(root).tipPosition.y, DoubleNear(50.0, 1e-6));

  EXPECT_THAT(skel.worldPose(child).headPosition.x, DoubleNear(10.0, 1e-6));
  EXPECT_THAT(skel.worldPose(child).headPosition.y, DoubleNear(50.0, 1e-6));
  EXPECT_THAT(skel.worldPose(child).tipPosition.x, DoubleNear(-10.0, 1e-6));
  EXPECT_THAT(skel.worldPose(child).tipPosition.y, DoubleNear(50.0, 1e-6));
}

TEST(Skeleton2DTest, HandCalculatedTwoBoneIkExactRightTriangle) {
  // 3-4-5 right triangle: upper=30, lower=40, target at (50, 0) from root (0, 0).
  // By law of cosines: cos(shoulder) = (2500 + 900 - 1600) / (2 * 50 * 30) = 1800 / 3000 = 0.6.
  // Elbow sits at (30 * 0.6, -30 * 0.8) = (18, -24) for bendDirection = +1, tip at (50, 0).
  Skeleton2D skel;
  const int upper = skel.addBone(Bone{
      .id = "upper",
      .parentIndex = -1,
      .restPosition = {0.0, 0.0},
      .length = 30.0,
  });
  const int lower = skel.addBone(Bone{
      .id = "lower",
      .parentIndex = upper,
      .restPosition = {30.0, 0.0},
      .length = 40.0,
  });
  skel.addTwoBoneIk(TwoBoneIkConstraint{
      .id = "arm_ik",
      .upperBoneIndex = upper,
      .lowerBoneIndex = lower,
      .targetPosition = {50.0, 0.0},
      .bendDirection = 1,
      .weight = 1.0,
  });

  skel.evaluateWorldPoses();

  EXPECT_THAT(skel.worldPose(upper).tipPosition.x, DoubleNear(18.0, 1e-6));
  EXPECT_THAT(skel.worldPose(upper).tipPosition.y, DoubleNear(-24.0, 1e-6));
  EXPECT_THAT(skel.worldPose(lower).tipPosition.x, DoubleNear(50.0, 1e-6));
  EXPECT_THAT(skel.worldPose(lower).tipPosition.y, DoubleNear(0.0, 1e-6));
  EXPECT_THAT(skel.bonePose(lower).rotationRadians,
              DoubleNear(MathConstants<double>::kHalfPi, 1e-6));
}

TEST(Skeleton2DTest, HandCalculatedLookAtConstraint) {
  Skeleton2D skel;
  const int base = skel.addBone(Bone{
      .id = "base",
      .parentIndex = -1,
      .restPosition = {0.0, 0.0},
      .restRotationRadians = MathConstants<double>::kHalfPi,
      .length = 10.0,
  });
  const int head = skel.addBone(Bone{
      .id = "head",
      .parentIndex = base,
      .restPosition = {10.0, 0.0},
      .length = 10.0,
  });
  // Head pivot is at (0, 10). Aim at (10, 20) -> world direction (+10, +10) = +45 deg.
  // Parent world angle is +90 deg, so local head angle = -45 deg.
  skel.addLookAt(LookAtConstraint{
      .id = "head_aim",
      .boneIndex = head,
      .targetPosition = {10.0, 20.0},
      .weight = 1.0,
  });
  skel.evaluateWorldPoses();

  EXPECT_THAT(skel.bonePose(head).rotationRadians,
              DoubleNear(-MathConstants<double>::kPi / 4.0, 1e-6));
  EXPECT_THAT(skel.worldPose(head).tipPosition.x,
              DoubleNear(10.0 * std::cos(MathConstants<double>::kPi / 4.0), 1e-6));
  EXPECT_THAT(skel.worldPose(head).tipPosition.y,
              DoubleNear(10.0 + 10.0 * std::sin(MathConstants<double>::kPi / 4.0), 1e-6));
}

TEST(Skeleton2DTest, SkinnedPathDeformsAndPreservesSmoothCubicJoints) {
  const std::string_view svgSource = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 120 120">
      <path id="sleeve" d="M 10 50 C 25 50 35 50 50 50 C 65 50 75 50 90 50" fill="none" stroke="black"/>
    </svg>
  )";
  ParseWarningSink warnings;
  auto parsed = svg::parser::SVGParser::ParseSVG(svgSource, warnings);
  ASSERT_FALSE(parsed.hasError());
  svg::SVGDocument doc = std::move(parsed.result());

  Skeleton2D skel;
  const int upper = skel.addBone(Bone{
      .id = "upper",
      .parentIndex = -1,
      .restPosition = {10.0, 50.0},
      .length = 40.0,
  });
  const int lower = skel.addBone(Bone{
      .id = "lower",
      .parentIndex = upper,
      .restPosition = {40.0, 0.0},
      .length = 40.0,
  });
  skel.addSkinnedPathBinding(SkinnedPathBinding{.elementId = "sleeve"});
  skel.bindDocument(doc);

  // Automatic weights should assign positive weights summing to 1 with <= 4 influences per point.
  ASSERT_EQ(skel.skinnedPathBindings().size(), 1u);
  const SkinnedPathBinding& skin = skel.skinnedPathBindings()[0];
  ASSERT_FALSE(skin.influences.empty());
  for (const VertexInfluence& inf : skin.influences) {
    EXPECT_GT(inf.count, 0u);
    EXPECT_LE(inf.count, 4u);
    double sum = 0.0;
    for (std::uint8_t k = 0; k < inf.count; ++k) {
      sum += inf.weights[k].weight;
    }
    EXPECT_THAT(sum, DoubleNear(1.0, 1e-9));
  }
  ASSERT_EQ(skin.smoothJoints.size(), 1u);

  // Bend elbow 90 degrees downward and apply to the SVG document.
  skel.bonePose(lower).rotationRadians = MathConstants<double>::kHalfPi;
  skel.evaluateWorldPoses();
  skel.applyToDocument(doc);

  const Path deformed = skel.evaluateSkinnedPath(skin);
  const auto pts = deformed.points();
  ASSERT_EQ(pts.size(), 7u);
  // Start stays near (10, 50); tip bends downward toward (50, 90).
  EXPECT_THAT(pts[0].x, DoubleNear(10.0, 1.0));
  EXPECT_THAT(pts[0].y, DoubleNear(50.0, 1.0));
  EXPECT_GT(pts[6].y, 80.0);

  // Verify interior cubic joint at pts[3] stays G1 smooth: incoming and outgoing tangents align.
  const Vector2d vIn = pts[3] - pts[2];
  const Vector2d vOut = pts[4] - pts[3];
  const double cosAngle = (vIn / vIn.length()).dot(vOut / vOut.length());
  EXPECT_THAT(cosAngle, DoubleNear(1.0, 1e-6));

  // Verify DOM <path> d attribute actually changed.
  const auto pathElem = doc.querySelector("#sleeve");
  ASSERT_TRUE(pathElem.has_value());
  EXPECT_NE(pathElem->cast<svg::SVGPathElement>().d(),
            "M 10 50 C 25 50 35 50 50 50 C 65 50 75 50 90 50");
}

TEST(Skeleton2DTest, SpringReactsToMotionAndSettlesDeterministically) {
  Skeleton2D skel;
  const int root = skel.addBone(Bone{
      .id = "root",
      .parentIndex = -1,
      .restPosition = {50.0, 50.0},
      .length = 20.0,
  });
  const int scarf = skel.addBone(Bone{
      .id = "scarf",
      .parentIndex = root,
      .restPosition = {20.0, 0.0},
      .length = 25.0,
  });
  skel.addSpring(SpringConstraint{
      .id = "scarf_spring",
      .boneIndex = scarf,
      .stiffness = 80.0,
      .damping = 10.0,
      .gravity = 0.0,
      .maxAngleRadians = 1.2,
      .weight = 1.0,
  });

  skel.evaluateWorldPoses();
  skel.stepSprings(1.0 / 60.0);

  // Sudden upward shift of root should trail the scarf downward (positive angle in SVG).
  for (int i = 0; i < 6; ++i) {
    skel.bonePose(root).position.y -= 8.0;
    skel.evaluateWorldPoses();
    skel.stepSprings(1.0 / 60.0);
  }
  const double deflected = skel.bonePose(scarf).rotationRadians;
  EXPECT_GT(std::abs(deflected), 0.05);

  // Hold root still and let the spring settle back near rest (0 rad).
  for (int i = 0; i < 120; ++i) {
    skel.bonePose(scarf).rotationRadians = 0.0;
    skel.evaluateWorldPoses();
    skel.stepSprings(1.0 / 60.0);
  }
  EXPECT_THAT(skel.bonePose(scarf).rotationRadians, DoubleNear(0.0, 0.02));
}

TEST(Skeleton2DTest, SlotsColorVariablesAndDrawOrderApplyToDom) {
  const std::string_view svgSource = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g id="parts">
        <rect id="part_a" x="10" y="10" width="20" height="20" fill="#111111"/>
        <rect id="part_b" x="15" y="15" width="20" height="20" fill="#222222"/>
      </g>
      <g id="hats">
        <circle id="hat_cap" cx="50" cy="20" r="10" fill="#ff0000"/>
        <rect id="hat_top" x="40" y="5" width="20" height="15" fill="#00ff00"/>
      </g>
    </svg>
  )";
  ParseWarningSink warnings;
  auto parsed = svg::parser::SVGParser::ParseSVG(svgSource, warnings);
  ASSERT_FALSE(parsed.hasError());
  svg::SVGDocument doc = std::move(parsed.result());

  Skeleton2D skel;
  skel.addSlot(Slot{
      .name = "hat",
      .optionElementIds = {"hat_cap", "hat_top"},
      .activeElementId = "hat_top",
  });
  skel.addColorVariableBinding(ColorVariableBinding{
      .elementId = "part_a",
      .attribute = "fill",
      .variableName = "primary",
  });
  skel.setColorVariable("primary", "#3366cc");
  skel.setDrawOrder({"part_b", "part_a"});

  skel.bindDocument(doc);
  skel.applyToDocument(doc);

  EXPECT_THAT(doc.querySelector("#hat_cap")->getAttribute("display"), Eq(RcString("none")));
  EXPECT_FALSE(doc.querySelector("#hat_top")->hasAttribute("display"));
  EXPECT_THAT(doc.querySelector("#part_a")->getAttribute("fill"), Eq(RcString("#3366cc")));

  const auto parts = doc.querySelector("#parts");
  ASSERT_TRUE(parts.has_value());
  ASSERT_TRUE(parts->firstChild().has_value());
  EXPECT_THAT(parts->firstChild()->id(), Eq(RcString("part_b")));
  ASSERT_TRUE(parts->lastChild().has_value());
  EXPECT_THAT(parts->lastChild()->id(), Eq(RcString("part_a")));
}

TEST(Skeleton2DTest, HandCalculatedRigidBindingTransform) {
  const std::string_view svgSource = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="arm_part" x="20" y="10" width="20" height="10" fill="#3366cc"/>
    </svg>
  )";
  ParseWarningSink warnings;
  auto parsed = svg::parser::SVGParser::ParseSVG(svgSource, warnings);
  ASSERT_FALSE(parsed.hasError());
  svg::SVGDocument doc = std::move(parsed.result());

  Skeleton2D skel;
  const int arm = skel.addBone(Bone{
      .id = "arm",
      .parentIndex = -1,
      .restPosition = {20.0, 15.0},
      .length = 20.0,
  });
  skel.addRigidBinding(RigidBinding{.elementId = "arm_part", .boneIndex = arm});
  skel.bindDocument(doc);

  // Rotate bone +90 deg around pivot (20, 15): local point (40, 15) maps to (20, 35).
  skel.bonePose(arm).rotationRadians = MathConstants<double>::kHalfPi;
  skel.evaluateWorldPoses();
  skel.applyToDocument(doc);

  const auto elem = doc.querySelector("#arm_part");
  ASSERT_TRUE(elem.has_value());
  const Transform2d posed = elem->cast<svg::SVGGraphicsElement>().transform();
  const Vector2d mapped = posed.transformPosition({40.0, 15.0});
  EXPECT_THAT(mapped.x, DoubleNear(20.0, 1e-6));
  EXPECT_THAT(mapped.y, DoubleNear(35.0, 1e-6));
}

}  // namespace
}  // namespace donner::engine
