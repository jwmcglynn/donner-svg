#include "donner/engine/physics2d/PhysicsDebugSvg.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>

#include "donner/base/Path.h"
#include "donner/svg/SVGWriter.h"

namespace donner::engine {
namespace {

using ::testing::HasSubstr;
using ::testing::IsTrue;

TEST(PhysicsDebugSvgTests, EmptyWorldProducesValidDocument) {
  PhysicsWorld2D world;
  svg::SVGDocument doc = BuildDebugSvgDocument(world);

  ASSERT_TRUE(doc.svgElement().viewBox().has_value());
  EXPECT_GT(doc.svgElement().viewBox()->width(), 0.0);
  EXPECT_GT(doc.svgElement().viewBox()->height(), 0.0);

  const Expected<std::string, xml::WriteError> serialized = svg::WriteSvg(doc);
  ASSERT_TRUE(serialized.has_value());
  EXPECT_THAT(serialized.value(), HasSubstr("<svg"));
  EXPECT_THAT(serialized.value(), HasSubstr("physics-shapes"));
}

TEST(PhysicsDebugSvgTests, ExportsAllShapeKindsAndOverlays) {
  PhysicsWorld2D world;

  BodyDesc staticDesc;
  staticDesc.type = BodyType::Static;
  staticDesc.position = {0.0, -1.0};
  const BodyId ground = world.createBody(staticDesc).value();
  ASSERT_TRUE(world.addBox(ground, BoxShape{.halfWidth = 8.0, .halfHeight = 0.5}).has_value());

  BodyDesc dynamicDesc;
  dynamicDesc.type = BodyType::Dynamic;
  dynamicDesc.position = {-2.0, 2.0};
  dynamicDesc.linearVelocity = {3.0, -1.0};
  const BodyId circleBody = world.createBody(dynamicDesc).value();
  ASSERT_TRUE(world.addCircle(circleBody, CircleShape{.radius = 0.5}).has_value());

  BodyDesc kinDesc;
  kinDesc.type = BodyType::Kinematic;
  kinDesc.position = {2.0, 1.5};
  const BodyId capBody = world.createBody(kinDesc).value();
  ASSERT_TRUE(
      world
          .addCapsule(capBody,
                      CapsuleShape{.center1 = {0.0, -0.4}, .center2 = {0.0, 0.4}, .radius = 0.25})
          .has_value());

  BodyDesc polyDesc;
  polyDesc.position = {0.0, 3.0};
  const BodyId polyBody = world.createBody(polyDesc).value();
  ASSERT_TRUE(
      world.addPolygon(polyBody, PolygonShape{.vertices = {{-0.5, 0.0}, {0.5, 0.0}, {0.0, 0.8}}})
          .has_value());

  BodyDesc sensorDesc;
  sensorDesc.type = BodyType::Static;
  sensorDesc.position = {4.0, 1.0};
  const BodyId sensorBody = world.createBody(sensorDesc).value();
  ShapeDesc sensorShape;
  sensorShape.isSensor = true;
  ASSERT_TRUE(world.addBox(sensorBody, BoxShape{.halfWidth = 1.0, .halfHeight = 1.0}, sensorShape)
                  .has_value());

  BodyDesc chainBodyDesc;
  chainBodyDesc.type = BodyType::Static;
  const BodyId chainBody = world.createBody(chainBodyDesc).value();
  ChainDesc openChain;
  openChain.points = {{-6.0, 0.0}, {-3.0, 0.5}, {0.0, 0.0}, {3.0, 0.5}};
  ASSERT_TRUE(world.addChain(chainBody, openChain).has_value());

  ChainDesc loopChain;
  loopChain.isLoop = true;
  loopChain.points = {{5.0, 0.0}, {6.0, 0.0}, {6.0, 1.0}, {5.0, 1.0}};
  ASSERT_TRUE(world.addChain(chainBody, loopChain).has_value());

  DebugSvgOptions options;
  options.drawVelocities = true;
  options.drawCircleOrientation = true;
  options.flipY = true;

  const CapsuleShape extraCharacter{
      .center1 = {0.0, 0.35},
      .center2 = {0.0, 1.25},
      .radius = 0.35,
  };

  svg::SVGDocument doc = BuildDebugSvgDocument(world, options, std::span(&extraCharacter, 1));
  ASSERT_TRUE(doc.svgElement().viewBox().has_value());

  const Expected<std::string, xml::WriteError> xml = svg::WriteSvg(doc);
  ASSERT_TRUE(xml.has_value());

  EXPECT_THAT(xml.value(), HasSubstr("<circle"));
  EXPECT_THAT(xml.value(), HasSubstr("<polygon"));
  EXPECT_THAT(xml.value(), HasSubstr("<polyline"));
  EXPECT_THAT(xml.value(), HasSubstr("<path"));
  EXPECT_THAT(xml.value(), HasSubstr("<line"));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"circle\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"box\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"capsule\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"polygon\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"chain\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"chain-loop\""));
  EXPECT_THAT(xml.value(), HasSubstr("data-shape-kind=\"character-capsule\""));
  EXPECT_THAT(xml.value(), HasSubstr("stroke-dasharray"));
  EXPECT_THAT(xml.value(), HasSubstr("physics-velocities"));
  EXPECT_THAT(xml.value(), HasSubstr("physics-overlays"));
  EXPECT_THAT(doc.svgElement().querySelector("#physics-shapes").has_value(), IsTrue());
}

}  // namespace
}  // namespace donner::engine
