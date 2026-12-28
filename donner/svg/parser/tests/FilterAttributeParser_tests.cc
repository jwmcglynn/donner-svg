/**
 * Tests that XML attributes are parsed and applied to `<filter>` and the elements inside it.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/Length.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGFilterElement.h"
#include "donner/svg/SVGMarkerElement.h"
#include "donner/svg/SVGPatternElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/parser/tests/AttributeParserTestUtils.h"

namespace donner::svg::parser {

TEST(FilterAttributeParserTest, FilterAttributes) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <filter id="f" x="-20%" y="-20%" width="140%" height="140%">
          <feGaussianBlur stdDeviation="5"/>
        </filter>
      </defs>
    </svg>
  )");

  auto filter = QueryElement<SVGFilterElement>(document, "#f");
  EXPECT_EQ(filter.x(), Lengthd(-20, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.y(), Lengthd(-20, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.width(), Lengthd(140, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.height(), Lengthd(140, Lengthd::Unit::Percent));
}

TEST(FilterAttributeParserTest, FilterCommonAttributes) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="base">
          <feGaussianBlur stdDeviation="1"/>
        </filter>
        <filter id="f" filterUnits="userSpaceOnUse" primitiveUnits="objectBoundingBox"
                href="#base"/>
      </defs>
    </svg>
  )");

  auto filter = QueryElement<SVGFilterElement>(document, "#f");
  EXPECT_EQ(filter.filterUnits(), FilterUnits::UserSpaceOnUse);
  EXPECT_EQ(filter.primitiveUnits(), PrimitiveUnits::ObjectBoundingBox);
  ASSERT_TRUE(filter.href().has_value());
  EXPECT_EQ(filter.href().value(), "#base");
}

/// @test Filter attributes read comments, escapes and white space like the other attributes with a
/// CSS grammar.
TEST(FilterAttributeParserTest, CssTokensInFilterAttributes) {
  SVGDocument document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="filter" filterUnits="/**/userSpaceOnUse" primitiveUnits="\6f bjectBoundingBox"
              color-interpolation-filters="sRGB/**/">
        <feGaussianBlur id="blur" stdDeviation=" 2/**/3 " edgeMode="wr\61p/**/"/>
        <feGaussianBlur id="invalid" stdDeviation="2/**/3/**/4" edgeMode="wr/**/ap"/>
        <feComposite id="composite" operator="\61rithmetic" k1="/**/1" k2="2/* open"/>
        <feBlend id="blend" mode="/* a */ screen "/>
        <feOffset id="offset" dx="/**/3" dy=" 4 "/>
      </filter>
    </svg>)");

  const auto& filter = QueryComponent<components::FilterComponent>(document, "#filter");
  EXPECT_THAT(filter.filterUnits, testing::Optional(FilterUnits::UserSpaceOnUse));
  EXPECT_THAT(filter.primitiveUnits, testing::Optional(PrimitiveUnits::ObjectBoundingBox));
  EXPECT_THAT(filter.colorInterpolationFilters, testing::Optional(ColorInterpolationFilters::SRGB));
  const auto& blur = QueryComponent<components::FEGaussianBlurComponent>(document, "#blur");
  EXPECT_THAT((std::array{blur.stdDeviationX, blur.stdDeviationY}), testing::ElementsAre(2, 3));
  EXPECT_THAT(blur.edgeMode, testing::Eq(FilterEdgeMode::Wrap));
  const auto& invalid = QueryComponent<components::FEGaussianBlurComponent>(document, "#invalid");
  EXPECT_THAT((std::array{invalid.stdDeviationX, invalid.stdDeviationY}),
              testing::ElementsAre(0, 0));
  EXPECT_THAT(invalid.edgeMode, testing::Eq(FilterEdgeMode::None));
  const auto& composite = QueryComponent<components::FECompositeComponent>(document, "#composite");
  EXPECT_THAT(composite.op, testing::Eq(CompositeOperator::Arithmetic));
  EXPECT_THAT((std::array{composite.k1, composite.k2}), testing::ElementsAre(1, 2));
  EXPECT_THAT(QueryComponent<components::FEBlendComponent>(document, "#blend").mode,
              testing::Eq(MixBlendMode::Screen));
  const auto& offset = QueryComponent<components::FEOffsetComponent>(document, "#offset");
  EXPECT_THAT((std::array{offset.dx, offset.dy}), testing::ElementsAre(3, 4));
}

TEST(FilterAttributeParserTest, ExperimentalFilterPrimitiveComponents) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="f" filterUnits="objectBoundingBox" primitiveUnits="userSpaceOnUse"
                color-interpolation-filters="linearRGB" href="#base">
          <feGaussianBlur id="blur" x="1" y="2" width="3" height="4" in="StrokePaint"
                          result="blurred" stdDeviation="2 3" edgeMode="wrap"/>
          <feComponentTransfer id="ct" in="SourceAlpha" result="transfer">
            <feFuncR id="funcR" type="table" tableValues="0, 0.5 1"/>
            <feFuncG id="funcG" type="discrete"/>
            <feFuncB id="funcB" type="linear" slope="2" intercept="3"/>
            <feFuncA id="funcA" type="gamma" amplitude="4" exponent="5" offset="6"/>
          </feComponentTransfer>
          <feColorMatrix id="cm" type="hueRotate" values="1 2 3"/>
          <feComposite id="comp" operator="arithmetic" in="SourceGraphic" in2="named"
                       k1="1" k2="2" k3="3" k4="4"/>
          <feDropShadow id="shadow" dx="7" dy="8" stdDeviation="9 10"/>
          <feMorphology id="morph" operator="dilate" radius="11 12"/>
          <feDisplacementMap id="disp" scale="13" xChannelSelector="R" yChannelSelector="G"/>
          <feImage id="img" href="test.png" preserveAspectRatio="none"/>
          <feDiffuseLighting id="diffuse" surfaceScale="14" diffuseConstant="-15">
            <feDistantLight id="distant" azimuth="16" elevation="17"/>
          </feDiffuseLighting>
          <feSpecularLighting id="spec" surfaceScale="18" specularConstant="-19"
                              specularExponent="20">
            <fePointLight id="point" x="21" y="22" z="23"/>
          </feSpecularLighting>
          <feSpotLight id="spot" x="24" y="25" z="26" pointsAtX="27" pointsAtY="28"
                       pointsAtZ="29" specularExponent="30" limitingConeAngle="31"/>
          <feConvolveMatrix id="conv" order="2 3" kernelMatrix="1 2 3 4 5 6" divisor="7"
                            bias="8" targetX="9" targetY="10" edgeMode="none"
                            preserveAlpha="true"/>
          <feTurbulence id="turb" baseFrequency="0.1 0.2" numOctaves="3" seed="4"
                        type="fractalNoise" stitchTiles="stitch"/>
          <feTile id="tile" in="FillPaint"/>
          <feOffset id="offset" dx="32" dy="33"/>
          <feMerge id="merge" result="merged">
            <feMergeNode id="mergeNode" in="FillPaint"/>
          </feMerge>
        </filter>
      </defs>
    </svg>
  )");

  auto filter = QueryElement<SVGFilterElement>(document, "#f");
  EXPECT_EQ(filter.filterUnits(), FilterUnits::ObjectBoundingBox);
  EXPECT_EQ(filter.primitiveUnits(), PrimitiveUnits::UserSpaceOnUse);
  ASSERT_TRUE(filter.href().has_value());
  EXPECT_EQ(filter.href().value(), "#base");
  EXPECT_EQ(QueryComponent<components::FilterComponent>(document, "#f").colorInterpolationFilters,
            ColorInterpolationFilters::LinearRGB);

  const auto& blurPrimitive =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#blur");
  ASSERT_TRUE(blurPrimitive.in.has_value());
  EXPECT_EQ(std::get<components::FilterStandardInput>(blurPrimitive.in->value),
            components::FilterStandardInput::StrokePaint);
  ASSERT_TRUE(blurPrimitive.result.has_value());
  EXPECT_EQ(blurPrimitive.result.value(), "blurred");
  EXPECT_EQ(blurPrimitive.x, Lengthd(1));
  EXPECT_EQ(blurPrimitive.y, Lengthd(2));
  EXPECT_EQ(blurPrimitive.width, Lengthd(3));
  EXPECT_EQ(blurPrimitive.height, Lengthd(4));

  const auto& blur = QueryComponent<components::FEGaussianBlurComponent>(document, "#blur");
  EXPECT_DOUBLE_EQ(blur.stdDeviationX, 2.0);
  EXPECT_DOUBLE_EQ(blur.stdDeviationY, 3.0);
  EXPECT_EQ(blur.edgeMode, components::FEGaussianBlurComponent::EdgeMode::Wrap);

  const auto& componentTransfer =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#ct");
  ASSERT_TRUE(componentTransfer.in.has_value());
  EXPECT_EQ(std::get<components::FilterStandardInput>(componentTransfer.in->value),
            components::FilterStandardInput::SourceAlpha);
  ASSERT_TRUE(componentTransfer.result.has_value());
  EXPECT_EQ(componentTransfer.result.value(), "transfer");

  const auto funcView = document.registry().view<components::FEFuncComponent>();
  const components::FEFuncComponent* funcR = nullptr;
  const components::FEFuncComponent* funcG = nullptr;
  const components::FEFuncComponent* funcB = nullptr;
  const components::FEFuncComponent* funcA = nullptr;
  for (const Entity entity : funcView) {
    const auto& func = funcView.get<components::FEFuncComponent>(entity);
    switch (func.channel) {
      case components::FEFuncComponent::Channel::R: funcR = &func; break;
      case components::FEFuncComponent::Channel::G: funcG = &func; break;
      case components::FEFuncComponent::Channel::B: funcB = &func; break;
      case components::FEFuncComponent::Channel::A: funcA = &func; break;
    }
  }

  ASSERT_NE(funcR, nullptr);
  EXPECT_EQ(funcR->type, components::FEFuncComponent::FuncType::Table);
  EXPECT_THAT(funcR->tableValues, testing::ElementsAre(0.0, 0.5, 1.0));

  ASSERT_NE(funcG, nullptr);
  EXPECT_EQ(funcG->type, components::FEFuncComponent::FuncType::Discrete);

  ASSERT_NE(funcB, nullptr);
  EXPECT_EQ(funcB->type, components::FEFuncComponent::FuncType::Linear);
  EXPECT_DOUBLE_EQ(funcB->slope, 2.0);
  EXPECT_DOUBLE_EQ(funcB->intercept, 3.0);

  ASSERT_NE(funcA, nullptr);
  EXPECT_EQ(funcA->type, components::FEFuncComponent::FuncType::Gamma);
  EXPECT_DOUBLE_EQ(funcA->amplitude, 4.0);
  EXPECT_DOUBLE_EQ(funcA->exponent, 5.0);
  EXPECT_DOUBLE_EQ(funcA->offset, 6.0);

  const auto& colorMatrix = QueryComponent<components::FEColorMatrixComponent>(document, "#cm");
  EXPECT_EQ(colorMatrix.type, components::FEColorMatrixComponent::Type::HueRotate);
  EXPECT_THAT(colorMatrix.values, testing::ElementsAre(1.0, 2.0, 3.0));

  const auto& compositePrimitive =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#comp");
  ASSERT_TRUE(compositePrimitive.in.has_value());
  EXPECT_EQ(std::get<components::FilterStandardInput>(compositePrimitive.in->value),
            components::FilterStandardInput::SourceGraphic);
  ASSERT_TRUE(compositePrimitive.in2.has_value());
  EXPECT_EQ(std::get<components::FilterInput::Named>(compositePrimitive.in2->value).name, "named");

  const auto& composite = QueryComponent<components::FECompositeComponent>(document, "#comp");
  EXPECT_EQ(composite.op, components::FECompositeComponent::Operator::Arithmetic);
  EXPECT_DOUBLE_EQ(composite.k1, 1.0);
  EXPECT_DOUBLE_EQ(composite.k2, 2.0);
  EXPECT_DOUBLE_EQ(composite.k3, 3.0);
  EXPECT_DOUBLE_EQ(composite.k4, 4.0);

  const auto& shadow = QueryComponent<components::FEDropShadowComponent>(document, "#shadow");
  EXPECT_DOUBLE_EQ(shadow.dx, 7.0);
  EXPECT_DOUBLE_EQ(shadow.dy, 8.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationX, 9.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationY, 10.0);

  const auto& morphology = QueryComponent<components::FEMorphologyComponent>(document, "#morph");
  EXPECT_EQ(morphology.op, components::FEMorphologyComponent::Operator::Dilate);
  EXPECT_DOUBLE_EQ(morphology.radiusX, 11.0);
  EXPECT_DOUBLE_EQ(morphology.radiusY, 12.0);

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp");
  EXPECT_DOUBLE_EQ(displacement.scale, 13.0);
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::R);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::G);

  const auto& image = QueryComponent<components::FEImageComponent>(document, "#img");
  EXPECT_EQ(image.href, "test.png");
  EXPECT_EQ(image.preserveAspectRatio, PreserveAspectRatio::None());
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#img").href, "test.png");

  const auto& diffuse =
      QueryComponent<components::FEDiffuseLightingComponent>(document, "#diffuse");
  EXPECT_DOUBLE_EQ(diffuse.surfaceScale, 14.0);
  EXPECT_DOUBLE_EQ(diffuse.diffuseConstant, 0.0);

  const auto& distant = QueryComponent<components::LightSourceComponent>(document, "#distant");
  EXPECT_DOUBLE_EQ(distant.azimuth, 16.0);
  EXPECT_DOUBLE_EQ(distant.elevation, 17.0);

  const auto& specular = QueryComponent<components::FESpecularLightingComponent>(document, "#spec");
  EXPECT_DOUBLE_EQ(specular.surfaceScale, 18.0);
  EXPECT_DOUBLE_EQ(specular.specularConstant, 0.0);
  EXPECT_DOUBLE_EQ(specular.specularExponent, 20.0);

  const auto& point = QueryComponent<components::LightSourceComponent>(document, "#point");
  EXPECT_DOUBLE_EQ(point.x, 21.0);
  EXPECT_DOUBLE_EQ(point.y, 22.0);
  EXPECT_DOUBLE_EQ(point.z, 23.0);

  const auto& spot = QueryComponent<components::LightSourceComponent>(document, "#spot");
  EXPECT_DOUBLE_EQ(spot.x, 24.0);
  EXPECT_DOUBLE_EQ(spot.y, 25.0);
  EXPECT_DOUBLE_EQ(spot.z, 26.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtX, 27.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtY, 28.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtZ, 29.0);
  EXPECT_DOUBLE_EQ(spot.spotExponent, 30.0);
  ASSERT_TRUE(spot.limitingConeAngle.has_value());
  EXPECT_DOUBLE_EQ(spot.limitingConeAngle.value(), 31.0);

  const auto& convolve = QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv");
  EXPECT_EQ(convolve.orderX, 2);
  EXPECT_EQ(convolve.orderY, 3);
  EXPECT_THAT(convolve.kernelMatrix, testing::ElementsAre(1.0, 2.0, 3.0, 4.0, 5.0, 6.0));
  ASSERT_TRUE(convolve.divisor.has_value());
  EXPECT_DOUBLE_EQ(convolve.divisor.value(), 7.0);
  EXPECT_DOUBLE_EQ(convolve.bias, 8.0);
  ASSERT_TRUE(convolve.targetX.has_value());
  ASSERT_TRUE(convolve.targetY.has_value());
  EXPECT_EQ(convolve.targetX.value(), 9);
  EXPECT_EQ(convolve.targetY.value(), 10);
  EXPECT_EQ(convolve.edgeMode, components::FEConvolveMatrixComponent::EdgeMode::None);
  EXPECT_TRUE(convolve.preserveAlpha);

  const auto& turbulence = QueryComponent<components::FETurbulenceComponent>(document, "#turb");
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyX, 0.1);
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyY, 0.2);
  EXPECT_EQ(turbulence.numOctaves, 3);
  EXPECT_DOUBLE_EQ(turbulence.seed, 4.0);
  EXPECT_EQ(turbulence.type, components::FETurbulenceComponent::Type::FractalNoise);
  EXPECT_TRUE(turbulence.stitchTiles);

  const auto& tilePrimitive =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#tile");
  ASSERT_TRUE(tilePrimitive.in.has_value());
  EXPECT_EQ(std::get<components::FilterStandardInput>(tilePrimitive.in->value),
            components::FilterStandardInput::FillPaint);

  const auto& offset = QueryComponent<components::FEOffsetComponent>(document, "#offset");
  EXPECT_DOUBLE_EQ(offset.dx, 32.0);
  EXPECT_DOUBLE_EQ(offset.dy, 33.0);

  const auto& mergePrimitive =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#merge");
  ASSERT_TRUE(mergePrimitive.result.has_value());
  EXPECT_EQ(mergePrimitive.result.value(), "merged");

  const auto& mergeNode = QueryComponent<components::FEMergeNodeComponent>(document, "#mergeNode");
  ASSERT_TRUE(mergeNode.in.has_value());
  EXPECT_EQ(std::get<components::FilterStandardInput>(mergeNode.in->value),
            components::FilterStandardInput::FillPaint);
}

TEST(FilterAttributeParserTest, ExperimentalFilterPrimitiveVariantMatricesAndWarnings) {
  const std::pair<const char*, components::FEBlendComponent::Mode> blendCases[] = {
      {"normal", components::FEBlendComponent::Mode::Normal},
      {"multiply", components::FEBlendComponent::Mode::Multiply},
      {"screen", components::FEBlendComponent::Mode::Screen},
      {"darken", components::FEBlendComponent::Mode::Darken},
      {"lighten", components::FEBlendComponent::Mode::Lighten},
      {"overlay", components::FEBlendComponent::Mode::Overlay},
      {"color-dodge", components::FEBlendComponent::Mode::ColorDodge},
      {"color-burn", components::FEBlendComponent::Mode::ColorBurn},
      {"hard-light", components::FEBlendComponent::Mode::HardLight},
      {"soft-light", components::FEBlendComponent::Mode::SoftLight},
      {"difference", components::FEBlendComponent::Mode::Difference},
      {"exclusion", components::FEBlendComponent::Mode::Exclusion},
      {"hue", components::FEBlendComponent::Mode::Hue},
      {"saturation", components::FEBlendComponent::Mode::Saturation},
      {"color", components::FEBlendComponent::Mode::Color},
      {"luminosity", components::FEBlendComponent::Mode::Luminosity},
  };

  for (const auto& [value, expected] : blendCases) {
    const std::string xml =
        std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter>)") +
        R"(<feBlend id="blend" mode=")" + value + R"("/></filter></defs></svg>)";
    auto document = ParseSVGExperimental(xml);
    EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend").mode, expected);
  }

  const std::pair<const char*, components::FECompositeComponent::Operator> compositeCases[] = {
      {"over", components::FECompositeComponent::Operator::Over},
      {"in", components::FECompositeComponent::Operator::In},
      {"out", components::FECompositeComponent::Operator::Out},
      {"atop", components::FECompositeComponent::Operator::Atop},
      {"xor", components::FECompositeComponent::Operator::Xor},
      {"lighter", components::FECompositeComponent::Operator::Lighter},
      {"arithmetic", components::FECompositeComponent::Operator::Arithmetic},
  };

  for (const auto& [value, expected] : compositeCases) {
    const std::string xml =
        std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter>)") +
        R"(<feComposite id="comp" operator=")" + value + R"("/></filter></defs></svg>)";
    auto document = ParseSVGExperimental(xml);
    EXPECT_EQ(QueryComponent<components::FECompositeComponent>(document, "#comp").op, expected);
  }

  const std::pair<const char*, components::FEColorMatrixComponent::Type> colorMatrixCases[] = {
      {"matrix", components::FEColorMatrixComponent::Type::Matrix},
      {"saturate", components::FEColorMatrixComponent::Type::Saturate},
      {"hueRotate", components::FEColorMatrixComponent::Type::HueRotate},
      {"luminanceToAlpha", components::FEColorMatrixComponent::Type::LuminanceToAlpha},
  };

  for (const auto& [value, expected] : colorMatrixCases) {
    const std::string xml =
        std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter>)") +
        R"(<feColorMatrix id="cm" type=")" + value + R"("/></filter></defs></svg>)";
    auto document = ParseSVGExperimental(xml);
    EXPECT_EQ(QueryComponent<components::FEColorMatrixComponent>(document, "#cm").type, expected);
  }

  const std::pair<const char*, components::FEGaussianBlurComponent::EdgeMode> blurCases[] = {
      {"none", components::FEGaussianBlurComponent::EdgeMode::None},
      {"duplicate", components::FEGaussianBlurComponent::EdgeMode::Duplicate},
      {"wrap", components::FEGaussianBlurComponent::EdgeMode::Wrap},
  };

  for (const auto& [value, expected] : blurCases) {
    const std::string xml =
        std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter>)") +
        R"(<feGaussianBlur id="blur" edgeMode=")" + value + R"("/></filter></defs></svg>)";
    auto document = ParseSVGExperimental(xml);
    EXPECT_EQ(QueryComponent<components::FEGaussianBlurComponent>(document, "#blur").edgeMode,
              expected);
  }

  ParseWarningSink warningSink;
  SVGParser::Options options;
  options.enableExperimental = true;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="bad-filter" filterUnits="bad" primitiveUnits="bad">
          <feGaussianBlur id="bad-blur-1" stdDeviation="1 2 extra"/>
          <feGaussianBlur id="bad-blur-2" stdDeviation="oops"/>
        </filter>
        <marker id="bad-marker" markerWidth="oops" markerHeight="5px" refX="10px" refY="3"
                orient="" markerUnits="bad"/>
        <pattern id="bad-pattern" patternUnits="bad" patternContentUnits="bad"
                 viewBox="oops" preserveAspectRatio="bad"/>
      </defs>
    </svg>
  )",
                                           warningSink, options);
  ASSERT_TRUE(maybeDocument.hasResult());
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid filterUnits value"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid stdDeviation value"))));
  // markerWidth/markerHeight/refX/refY now accept length units (e.g. "5px"), so a non-numeric
  // value like "oops" produces a length-parse warning rather than the old bespoke message.
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Failed to parse number"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid angle value"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid patternUnits value"))));
}

TEST(FilterAttributeParserTest, ExperimentalWarningAndFallbackBranches) {
  ParseWarningSink warningSink;
  SVGParser::Options options;
  options.enableExperimental = true;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <linearGradient id="g">
          <stop id="bad-stop-a" offset="oops"/>
          <stop id="bad-stop-b" offset="10% foo"/>
        </linearGradient>
        <filter id="f" color-interpolation-filters="sRGB">
          <feColorMatrix id="cm-empty" values=" "/>
          <feColorMatrix id="cm-invalid" values="1 bad"/>
          <feDisplacementMap id="disp-ba" xChannelSelector="B" yChannelSelector="A"/>
          <feConvolveMatrix id="conv-wrap" kernelMatrix="1 bad" edgeMode="wrap"/>
          <feTurbulence id="turb-default" type="turbulence"/>
          <feImage id="img-invalid" preserveAspectRatio="bad"/>
        </filter>
        <pattern id="p" patternUnits="objectBoundingBox" patternContentUnits="userSpaceOnUse"/>
        <polygon id="poly" points="0,0 10,10 bad"/>
        <polyline id="line" points="0,0 10,10 bad"/>
        <style id="style" type="text/plain"/>
        <symbol id="sym" refX="bad" refY="bad"/>
        <text id="text" lengthAdjust="spacingAndGlyphs" x="1 bad" y="2 bad" dx="3 bad"
              dy="4 bad" rotate="5deg bad">a</text>
        <text><tspan id="span" x="1 bad" y="2 bad" dx="3 bad" dy="4 bad" rotate="5deg bad"
                     textLength="6" lengthAdjust="spacingAndGlyphs">b</tspan></text>
        <marker id="marker" markerUnits="strokeWidth" orient="45deg"/>
      </defs>
      <rect id="r" x="oops" width="10 foo" height="5"/>
    </svg>
  )",
                                           warningSink, options);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  EXPECT_EQ(QueryComponent<components::FilterComponent>(document, "#f").colorInterpolationFilters,
            ColorInterpolationFilters::SRGB);
  EXPECT_EQ(
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-ba").xChannelSelector,
      components::FEDisplacementMapComponent::Channel::B);
  EXPECT_EQ(
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-ba").yChannelSelector,
      components::FEDisplacementMapComponent::Channel::A);
  EXPECT_EQ(QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-wrap").edgeMode,
            components::FEConvolveMatrixComponent::EdgeMode::Wrap);
  EXPECT_EQ(QueryComponent<components::FETurbulenceComponent>(document, "#turb-default").type,
            components::FETurbulenceComponent::Type::Turbulence);

  auto pattern = QueryElement<SVGPatternElement>(document, "#p");
  EXPECT_EQ(pattern.patternUnits(), PatternUnits::ObjectBoundingBox);
  EXPECT_EQ(pattern.patternContentUnits(), PatternContentUnits::UserSpaceOnUse);

  auto marker = QueryElement<SVGMarkerElement>(document, "#marker");
  EXPECT_EQ(marker.markerUnits(), MarkerUnits::StrokeWidth);
  EXPECT_EQ(marker.orient(), MarkerOrient::AngleRadians(MathConstants<double>::kPi / 4.0));

  auto span = document.querySelector("#span");
  ASSERT_TRUE(span.has_value());
  EXPECT_THAT(span->cast<SVGTSpanElement>().textLength(), testing::Optional(Lengthd(6)));
  EXPECT_EQ(span->cast<SVGTSpanElement>().lengthAdjust(), LengthAdjust::SpacingAndGlyphs);

  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Failed to parse number"))));
  EXPECT_THAT(
      warningSink.warnings(),
      testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                       testing::HasSubstr("Unexpected data at end of attribute"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("Invalid <style> element type"))));
  // <symbol refX="bad"> is neither a keyword (left/center/right) nor a valid <length>, so the
  // length subparser reports the error.
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("Invalid length or percentage"))));
}

TEST(FilterAttributeParserTest, ExperimentalFilterNumericFallbackBranches) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter>
          <feComponentTransfer>
            <feFuncR id="identity" type="identity" tableValues="0, bad"
                     slope="2x" intercept="3x" amplitude="4x" exponent="5x" offset="6x"/>
            <feFuncG id="trailing" type="table" tableValues="0, 0.5, "/>
          </feComponentTransfer>
          <feDropShadow id="shadow" stdDeviation="4 bad"/>
          <feMorphology id="erode-one" operator="erode" radius="5"/>
          <feMorphology id="erode-extra" radius="5 6 7"/>
          <feDisplacementMap id="disp-gr" scale="8x" xChannelSelector="G" yChannelSelector="R"/>
        </filter>
      </defs>
    </svg>
  )");

  const auto funcView = document.registry().view<components::FEFuncComponent>();
  const components::FEFuncComponent* identity = nullptr;
  const components::FEFuncComponent* trailing = nullptr;
  for (const Entity entity : funcView) {
    const auto& func = funcView.get<components::FEFuncComponent>(entity);
    switch (func.channel) {
      case components::FEFuncComponent::Channel::R: identity = &func; break;
      case components::FEFuncComponent::Channel::G: trailing = &func; break;
      case components::FEFuncComponent::Channel::B:
      case components::FEFuncComponent::Channel::A: break;
    }
  }

  ASSERT_NE(identity, nullptr);
  EXPECT_EQ(identity->type, components::FEFuncComponent::FuncType::Identity);
  EXPECT_THAT(identity->tableValues, testing::IsEmpty());
  EXPECT_DOUBLE_EQ(identity->slope, 1.0);
  EXPECT_DOUBLE_EQ(identity->intercept, 0.0);
  EXPECT_DOUBLE_EQ(identity->amplitude, 1.0);
  EXPECT_DOUBLE_EQ(identity->exponent, 1.0);
  EXPECT_DOUBLE_EQ(identity->offset, 0.0);

  ASSERT_NE(trailing, nullptr);
  EXPECT_EQ(trailing->type, components::FEFuncComponent::FuncType::Table);
  EXPECT_THAT(trailing->tableValues, testing::ElementsAre(0.0, 0.5));

  const auto& shadow = QueryComponent<components::FEDropShadowComponent>(document, "#shadow");
  EXPECT_DOUBLE_EQ(shadow.stdDeviationX, 2.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationY, 2.0);

  const auto& erodeOne = QueryComponent<components::FEMorphologyComponent>(document, "#erode-one");
  EXPECT_EQ(erodeOne.op, components::FEMorphologyComponent::Operator::Erode);
  EXPECT_DOUBLE_EQ(erodeOne.radiusX, 5.0);
  EXPECT_DOUBLE_EQ(erodeOne.radiusY, 5.0);

  const auto& erodeExtra =
      QueryComponent<components::FEMorphologyComponent>(document, "#erode-extra");
  EXPECT_DOUBLE_EQ(erodeExtra.radiusX, 0.0);
  EXPECT_DOUBLE_EQ(erodeExtra.radiusY, 0.0);

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-gr");
  EXPECT_DOUBLE_EQ(displacement.scale, 0.0);
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::G);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::R);
}

TEST(FilterAttributeParserTest, ExperimentalFilterRemainingInputAndEnumBranches) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs>
        <filter id="f" filterUnits="userSpaceOnUse" primitiveUnits="objectBoundingBox"
                color-interpolation-filters="sRGB" x="-10%" y="-20%" width="120%"
                height="130%" xlink:href="#base">
          <feOffset id="background" in="BackgroundImage" result="bg" dx="1" dy="2"/>
          <feDisplacementMap id="disp-ab" xChannelSelector="A" yChannelSelector="B"/>
          <feConvolveMatrix id="conv-dup" order="5" edgeMode="duplicate"
                            preserveAlpha="false"/>
          <feTurbulence id="turb-one" baseFrequency="0.25" numOctaves="2x" seed="3x"
                        type="bad" stitchTiles="noStitch"/>
          <feImage id="img-xlink" xlink:href="legacy.png" preserveAspectRatio="bad"/>
          <feDiffuseLighting id="diff-positive" diffuseConstant="2" surfaceScale="3"/>
          <feSpecularLighting id="spec-positive" specularConstant="4" specularExponent="5"/>
        </filter>
      </defs>
    </svg>
  )");

  auto filter = QueryElement<SVGFilterElement>(document, "#f");
  EXPECT_EQ(filter.filterUnits(), FilterUnits::UserSpaceOnUse);
  EXPECT_EQ(filter.primitiveUnits(), PrimitiveUnits::ObjectBoundingBox);
  EXPECT_EQ(filter.x(), Lengthd(-10, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.y(), Lengthd(-20, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.width(), Lengthd(120, Lengthd::Unit::Percent));
  EXPECT_EQ(filter.height(), Lengthd(130, Lengthd::Unit::Percent));
  EXPECT_THAT(filter.href(), testing::Optional(RcString("#base")));
  EXPECT_EQ(QueryComponent<components::FilterComponent>(document, "#f").colorInterpolationFilters,
            ColorInterpolationFilters::SRGB);

  const auto& background =
      QueryComponent<components::FilterPrimitiveComponent>(document, "#background");
  ASSERT_TRUE(background.in.has_value());
  ASSERT_TRUE(std::holds_alternative<components::FilterStandardInput>(background.in->value));
  EXPECT_EQ(std::get<components::FilterStandardInput>(background.in->value),
            components::FilterStandardInput::BackgroundImage);
  EXPECT_THAT(background.result, testing::Optional(RcString("bg")));

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-ab");
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::A);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::B);

  const auto& convolve =
      QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-dup");
  EXPECT_EQ(convolve.orderX, 5);
  EXPECT_EQ(convolve.orderY, 5);
  EXPECT_EQ(convolve.edgeMode, components::FEConvolveMatrixComponent::EdgeMode::Duplicate);
  EXPECT_FALSE(convolve.preserveAlpha);

  const auto& turbulence = QueryComponent<components::FETurbulenceComponent>(document, "#turb-one");
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyX, 0.25);
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyY, 0.25);
  EXPECT_EQ(turbulence.numOctaves, 1);
  EXPECT_DOUBLE_EQ(turbulence.seed, 0.0);
  EXPECT_EQ(turbulence.type, components::FETurbulenceComponent::Type::Turbulence);
  EXPECT_FALSE(turbulence.stitchTiles);

  const auto& image = QueryComponent<components::FEImageComponent>(document, "#img-xlink");
  EXPECT_EQ(image.href, "legacy.png");
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#img-xlink").href, "legacy.png");

  const auto& diffuse =
      QueryComponent<components::FEDiffuseLightingComponent>(document, "#diff-positive");
  EXPECT_DOUBLE_EQ(diffuse.diffuseConstant, 2.0);
  EXPECT_DOUBLE_EQ(diffuse.surfaceScale, 3.0);

  const auto& specular =
      QueryComponent<components::FESpecularLightingComponent>(document, "#spec-positive");
  EXPECT_DOUBLE_EQ(specular.specularConstant, 4.0);
  EXPECT_DOUBLE_EQ(specular.specularExponent, 5.0);
}

TEST(FilterAttributeParserTest, ExperimentalFilterAdditionalVariantBranches) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="f" color-interpolation-filters="linearRGB">
          <feBlend id="blend-color-dodge" mode="color-dodge"/>
          <feBlend id="blend-color-burn" mode="color-burn"/>
          <feBlend id="blend-hard-light" mode="hard-light"/>
          <feBlend id="blend-soft-light" mode="soft-light"/>
          <feBlend id="blend-difference" mode="difference"/>
          <feBlend id="blend-exclusion" mode="exclusion"/>
          <feBlend id="blend-hue" mode="hue"/>
          <feBlend id="blend-saturation" mode="saturation"/>
          <feBlend id="blend-color" mode="color"/>
          <feBlend id="blend-luminosity" mode="luminosity"/>
          <feComposite id="comp-arithmetic" operator="arithmetic" k1="1" k2="2" k3="3" k4="4"/>
          <feComposite id="comp-xor" operator="xor"/>
          <feDropShadow id="shadow-offset" dx="7" dy="8" stdDeviation="9,10"/>
          <feMorphology id="morph-dilate" operator="dilate" radius="3,4"/>
          <feDisplacementMap id="disp-ba" scale="5" xChannelSelector="B" yChannelSelector="A"/>
          <feImage id="image-href" href="image.png" preserveAspectRatio="xMidYMid meet"/>
          <feDiffuseLighting id="diff-negative" diffuseConstant="-2" surfaceScale="6">
            <feDistantLight id="distant" azimuth="45" elevation="30"/>
          </feDiffuseLighting>
          <feSpecularLighting id="spec-negative" specularConstant="-3" specularExponent="12"
                              surfaceScale="7">
            <fePointLight id="point" x="1" y="2" z="3"/>
            <feSpotLight id="spot" x="4" y="5" z="6" pointsAtX="7" pointsAtY="8"
                         pointsAtZ="9" specularExponent="10" limitingConeAngle="11"/>
          </feSpecularLighting>
          <feConvolveMatrix id="conv-full" order="2 4" kernelMatrix="1, 2
3 4" divisor="5" bias="6" targetX="1" targetY="2" edgeMode="wrap" preserveAlpha="true"/>
          <feConvolveMatrix id="conv-none" edgeMode="none"/>
          <feConvolveMatrix id="conv-partial-kernel" kernelMatrix="1 bad"/>
          <feTurbulence id="turb-full" baseFrequency="0.1 0.2" numOctaves="3" seed="4"
                        type="fractalNoise" stitchTiles="stitch"/>
          <feOffset id="offset" dx="12" dy="13"/>
          <feMerge><feMergeNode id="merge-node" in="SourceGraphic"/></feMerge>
        </filter>
      </defs>
    </svg>
  )");

  EXPECT_EQ(QueryComponent<components::FilterComponent>(document, "#f").colorInterpolationFilters,
            ColorInterpolationFilters::LinearRGB);

  using BlendMode = components::FEBlendComponent::Mode;
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-color-dodge").mode,
            BlendMode::ColorDodge);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-color-burn").mode,
            BlendMode::ColorBurn);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-hard-light").mode,
            BlendMode::HardLight);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-soft-light").mode,
            BlendMode::SoftLight);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-difference").mode,
            BlendMode::Difference);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-exclusion").mode,
            BlendMode::Exclusion);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-hue").mode,
            BlendMode::Hue);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-saturation").mode,
            BlendMode::Saturation);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-color").mode,
            BlendMode::Color);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend-luminosity").mode,
            BlendMode::Luminosity);

  const auto& composite =
      QueryComponent<components::FECompositeComponent>(document, "#comp-arithmetic");
  EXPECT_EQ(composite.op, components::FECompositeComponent::Operator::Arithmetic);
  EXPECT_DOUBLE_EQ(composite.k1, 1.0);
  EXPECT_DOUBLE_EQ(composite.k2, 2.0);
  EXPECT_DOUBLE_EQ(composite.k3, 3.0);
  EXPECT_DOUBLE_EQ(composite.k4, 4.0);
  EXPECT_EQ(QueryComponent<components::FECompositeComponent>(document, "#comp-xor").op,
            components::FECompositeComponent::Operator::Xor);

  const auto& shadow =
      QueryComponent<components::FEDropShadowComponent>(document, "#shadow-offset");
  EXPECT_DOUBLE_EQ(shadow.dx, 7.0);
  EXPECT_DOUBLE_EQ(shadow.dy, 8.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationX, 9.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationY, 10.0);

  const auto& morphology =
      QueryComponent<components::FEMorphologyComponent>(document, "#morph-dilate");
  EXPECT_EQ(morphology.op, components::FEMorphologyComponent::Operator::Dilate);
  EXPECT_DOUBLE_EQ(morphology.radiusX, 3.0);
  EXPECT_DOUBLE_EQ(morphology.radiusY, 4.0);

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-ba");
  EXPECT_DOUBLE_EQ(displacement.scale, 5.0);
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::B);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::A);

  EXPECT_EQ(QueryComponent<components::FEImageComponent>(document, "#image-href").href,
            "image.png");
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#image-href").href, "image.png");

  const auto& diffuse =
      QueryComponent<components::FEDiffuseLightingComponent>(document, "#diff-negative");
  EXPECT_DOUBLE_EQ(diffuse.surfaceScale, 6.0);
  EXPECT_DOUBLE_EQ(diffuse.diffuseConstant, 0.0);
  const auto& distant = QueryComponent<components::LightSourceComponent>(document, "#distant");
  EXPECT_DOUBLE_EQ(distant.azimuth, 45.0);
  EXPECT_DOUBLE_EQ(distant.elevation, 30.0);

  const auto& specular =
      QueryComponent<components::FESpecularLightingComponent>(document, "#spec-negative");
  EXPECT_DOUBLE_EQ(specular.surfaceScale, 7.0);
  EXPECT_DOUBLE_EQ(specular.specularConstant, 0.0);
  EXPECT_DOUBLE_EQ(specular.specularExponent, 12.0);
  const auto& point = QueryComponent<components::LightSourceComponent>(document, "#point");
  EXPECT_DOUBLE_EQ(point.x, 1.0);
  EXPECT_DOUBLE_EQ(point.y, 2.0);
  EXPECT_DOUBLE_EQ(point.z, 3.0);
  const auto& spot = QueryComponent<components::LightSourceComponent>(document, "#spot");
  EXPECT_DOUBLE_EQ(spot.x, 4.0);
  EXPECT_DOUBLE_EQ(spot.y, 5.0);
  EXPECT_DOUBLE_EQ(spot.z, 6.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtX, 7.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtY, 8.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtZ, 9.0);
  EXPECT_DOUBLE_EQ(spot.spotExponent, 10.0);
  EXPECT_THAT(spot.limitingConeAngle, testing::Optional(11.0));

  const auto& convolve =
      QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-full");
  EXPECT_EQ(convolve.orderX, 2);
  EXPECT_EQ(convolve.orderY, 4);
  EXPECT_THAT(convolve.kernelMatrix, testing::ElementsAre(1.0, 2.0, 3.0, 4.0));
  EXPECT_THAT(convolve.divisor, testing::Optional(5.0));
  EXPECT_DOUBLE_EQ(convolve.bias, 6.0);
  EXPECT_THAT(convolve.targetX, testing::Optional(1));
  EXPECT_THAT(convolve.targetY, testing::Optional(2));
  EXPECT_EQ(convolve.edgeMode, components::FEConvolveMatrixComponent::EdgeMode::Wrap);
  EXPECT_TRUE(convolve.preserveAlpha);
  EXPECT_EQ(QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-none").edgeMode,
            components::FEConvolveMatrixComponent::EdgeMode::None);
  EXPECT_THAT(
      QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-partial-kernel")
          .kernelMatrix,
      testing::IsEmpty());

  const auto& turbulence =
      QueryComponent<components::FETurbulenceComponent>(document, "#turb-full");
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyX, 0.1);
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyY, 0.2);
  EXPECT_EQ(turbulence.numOctaves, 3);
  EXPECT_DOUBLE_EQ(turbulence.seed, 4.0);
  EXPECT_EQ(turbulence.type, components::FETurbulenceComponent::Type::FractalNoise);
  EXPECT_TRUE(turbulence.stitchTiles);

  const auto& offset = QueryComponent<components::FEOffsetComponent>(document, "#offset");
  EXPECT_DOUBLE_EQ(offset.dx, 12.0);
  EXPECT_DOUBLE_EQ(offset.dy, 13.0);

  const auto& mergeNode = QueryComponent<components::FEMergeNodeComponent>(document, "#merge-node");
  ASSERT_TRUE(mergeNode.in.has_value());
  EXPECT_TRUE(std::holds_alternative<components::FilterStandardInput>(mergeNode.in->value));
  EXPECT_EQ(std::get<components::FilterStandardInput>(mergeNode.in->value),
            components::FilterStandardInput::SourceGraphic);
}

TEST(FilterAttributeParserTest, ExperimentalFilterInvalidNumberBranchesPreserveDefaults) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="f">
        <feComposite id="comp-invalid" operator="lighter" k1="1px" k2="bad" k3="3px" k4="4px"/>
        <feDropShadow id="shadow-invalid" dx="bad" dy="8px" stdDeviation="bad"/>
        <feMorphology id="morph-extra" radius="1 2 3"/>
        <feDisplacementMap id="disp-rg" scale="5px" xChannelSelector="R" yChannelSelector="G"/>
        <feDiffuseLighting id="diff-invalid" surfaceScale="6px" diffuseConstant="bad"/>
        <feSpecularLighting id="spec-invalid" surfaceScale="7px" specularConstant="bad"
                            specularExponent="12px"/>
        <feDistantLight id="distant-invalid" azimuth="45px" elevation="bad"/>
        <fePointLight id="point-invalid" x="1px" y="bad" z="3px"/>
        <feSpotLight id="spot-invalid" x="4px" y="bad" z="6px" pointsAtX="7px"
                     pointsAtY="bad" pointsAtZ="9px" specularExponent="10px"
                     limitingConeAngle="11px"/>
        <feConvolveMatrix id="conv-invalid" order="bad" kernelMatrix=" &#10;&#13;&#9;,1 bad"
                          divisor="bad" bias="bad" targetX="bad" targetY="bad"
                          edgeMode="duplicate" preserveAlpha="false"/>
        <feTurbulence id="turb-invalid" baseFrequency="0.5 bad" numOctaves="3px"
                      seed="bad" type="turbulence" stitchTiles="noStitch"/>
        <feOffset id="offset-invalid" dx="12px" dy="bad"/>
        <feImage id="image-invalid" preserveAspectRatio="bad"/>
      </filter>
    </svg>
  )");

  const auto& composite =
      QueryComponent<components::FECompositeComponent>(document, "#comp-invalid");
  EXPECT_EQ(composite.op, components::FECompositeComponent::Operator::Lighter);
  EXPECT_DOUBLE_EQ(composite.k1, 0.0);
  EXPECT_DOUBLE_EQ(composite.k2, 0.0);
  EXPECT_DOUBLE_EQ(composite.k3, 0.0);
  EXPECT_DOUBLE_EQ(composite.k4, 0.0);

  const auto& shadow =
      QueryComponent<components::FEDropShadowComponent>(document, "#shadow-invalid");
  EXPECT_DOUBLE_EQ(shadow.dx, 2.0);
  EXPECT_DOUBLE_EQ(shadow.dy, 2.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationX, 2.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationY, 2.0);

  const auto& morphology =
      QueryComponent<components::FEMorphologyComponent>(document, "#morph-extra");
  EXPECT_DOUBLE_EQ(morphology.radiusX, 0.0);
  EXPECT_DOUBLE_EQ(morphology.radiusY, 0.0);

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-rg");
  EXPECT_DOUBLE_EQ(displacement.scale, 0.0);
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::R);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::G);

  const auto& diffuse =
      QueryComponent<components::FEDiffuseLightingComponent>(document, "#diff-invalid");
  EXPECT_DOUBLE_EQ(diffuse.surfaceScale, 1.0);
  EXPECT_DOUBLE_EQ(diffuse.diffuseConstant, 1.0);

  const auto& specular =
      QueryComponent<components::FESpecularLightingComponent>(document, "#spec-invalid");
  EXPECT_DOUBLE_EQ(specular.surfaceScale, 1.0);
  EXPECT_DOUBLE_EQ(specular.specularConstant, 1.0);
  EXPECT_DOUBLE_EQ(specular.specularExponent, 1.0);

  const auto& distant =
      QueryComponent<components::LightSourceComponent>(document, "#distant-invalid");
  EXPECT_DOUBLE_EQ(distant.azimuth, 0.0);
  EXPECT_DOUBLE_EQ(distant.elevation, 0.0);

  const auto& point = QueryComponent<components::LightSourceComponent>(document, "#point-invalid");
  EXPECT_DOUBLE_EQ(point.x, 0.0);
  EXPECT_DOUBLE_EQ(point.y, 0.0);
  EXPECT_DOUBLE_EQ(point.z, 0.0);

  const auto& spot = QueryComponent<components::LightSourceComponent>(document, "#spot-invalid");
  EXPECT_DOUBLE_EQ(spot.x, 0.0);
  EXPECT_DOUBLE_EQ(spot.y, 0.0);
  EXPECT_DOUBLE_EQ(spot.z, 0.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtX, 0.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtY, 0.0);
  EXPECT_DOUBLE_EQ(spot.pointsAtZ, 0.0);
  EXPECT_DOUBLE_EQ(spot.spotExponent, 1.0);
  EXPECT_EQ(spot.limitingConeAngle, std::nullopt);

  const auto& convolve =
      QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-invalid");
  EXPECT_EQ(convolve.orderX, 3);
  EXPECT_EQ(convolve.orderY, 3);
  EXPECT_THAT(convolve.kernelMatrix, testing::IsEmpty());
  EXPECT_EQ(convolve.divisor, std::nullopt);
  EXPECT_DOUBLE_EQ(convolve.bias, 0.0);
  EXPECT_EQ(convolve.targetX, std::nullopt);
  EXPECT_EQ(convolve.targetY, std::nullopt);
  EXPECT_EQ(convolve.edgeMode, components::FEConvolveMatrixComponent::EdgeMode::Duplicate);
  EXPECT_FALSE(convolve.preserveAlpha);

  const auto& turbulence =
      QueryComponent<components::FETurbulenceComponent>(document, "#turb-invalid");
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyX, 0.0);
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyY, 0.0);
  EXPECT_EQ(turbulence.numOctaves, 1);
  EXPECT_DOUBLE_EQ(turbulence.seed, 0.0);
  EXPECT_EQ(turbulence.type, components::FETurbulenceComponent::Type::Turbulence);
  EXPECT_FALSE(turbulence.stitchTiles);

  const auto& offset = QueryComponent<components::FEOffsetComponent>(document, "#offset-invalid");
  EXPECT_DOUBLE_EQ(offset.dx, 0.0);
  EXPECT_DOUBLE_EQ(offset.dy, 0.0);
}

// feDropShadow dx/dy are <number>, not <length-percentage>, so percentage values are invalid and
// the attributes keep their initial value of 2.
TEST(FilterAttributeParserTest, ExperimentalDropShadowPercentOffsetKeepsDefaults) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="f">
        <feDropShadow id="shadow-percent" dx="10%" dy="20%" stdDeviation="6"/>
      </filter>
    </svg>
  )");

  const auto& shadow =
      QueryComponent<components::FEDropShadowComponent>(document, "#shadow-percent");
  EXPECT_DOUBLE_EQ(shadow.dx, 2.0);
  EXPECT_DOUBLE_EQ(shadow.dy, 2.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationX, 6.0);
  EXPECT_DOUBLE_EQ(shadow.stdDeviationY, 6.0);
}

TEST(FilterAttributeParserTest, ExperimentalFilterSeparatorAndInvalidEnumFallbackBranches) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="f">
          <feComponentTransfer>
            <feFuncR id="func-separators" type="bad" tableValues="&#10;,&#9;0&#13;,1 "/>
          </feComponentTransfer>
          <feColorMatrix id="cm-separators" values="&#10;,&#9;1&#13;,2 "/>
          <feMorphology id="morph-second-bad" radius="5 bad"/>
          <feDisplacementMap id="disp-invalid-channels" xChannelSelector="bad"
                             yChannelSelector="bad"/>
          <feConvolveMatrix id="conv-order-second-bad" order="2 bad"
                            kernelMatrix="&#10;,&#9;1&#13;,2 " edgeMode="bad"
                            preserveAlpha="bad"/>
          <feTurbulence id="turb-second-bad" baseFrequency="0.25 bad" type="bad"
                        stitchTiles="bad"/>
        </filter>
      </defs>
    </svg>
  )");

  const auto funcView = document.registry().view<components::FEFuncComponent>();
  const components::FEFuncComponent* func = nullptr;
  for (const Entity entity : funcView) {
    const auto& candidate = funcView.get<components::FEFuncComponent>(entity);
    if (candidate.channel == components::FEFuncComponent::Channel::R) {
      func = &candidate;
      break;
    }
  }
  ASSERT_NE(func, nullptr);
  EXPECT_EQ(func->type, components::FEFuncComponent::FuncType::Identity);
  EXPECT_THAT(func->tableValues, testing::IsEmpty());

  EXPECT_THAT(QueryComponent<components::FEColorMatrixComponent>(document, "#cm-separators").values,
              testing::IsEmpty());

  const auto& morphology =
      QueryComponent<components::FEMorphologyComponent>(document, "#morph-second-bad");
  EXPECT_DOUBLE_EQ(morphology.radiusX, 0.0);
  EXPECT_DOUBLE_EQ(morphology.radiusY, 0.0);

  const auto& displacement =
      QueryComponent<components::FEDisplacementMapComponent>(document, "#disp-invalid-channels");
  EXPECT_EQ(displacement.xChannelSelector, components::FEDisplacementMapComponent::Channel::A);
  EXPECT_EQ(displacement.yChannelSelector, components::FEDisplacementMapComponent::Channel::A);

  const auto& convolve =
      QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv-order-second-bad");
  EXPECT_EQ(convolve.orderX, 3);
  EXPECT_EQ(convolve.orderY, 3);
  EXPECT_THAT(convolve.kernelMatrix, testing::IsEmpty());
  EXPECT_EQ(convolve.edgeMode, components::FEConvolveMatrixComponent::EdgeMode::Duplicate);
  EXPECT_FALSE(convolve.preserveAlpha);

  const auto& turbulence =
      QueryComponent<components::FETurbulenceComponent>(document, "#turb-second-bad");
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyX, 0.0);
  EXPECT_DOUBLE_EQ(turbulence.baseFrequencyY, 0.0);
  EXPECT_EQ(turbulence.type, components::FETurbulenceComponent::Type::Turbulence);
  EXPECT_FALSE(turbulence.stitchTiles);
}

TEST(FilterAttributeParserTest, FilterEnumInvalidValuesKeepDefaults) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="f" color-interpolation-filters="bad">
        <feGaussianBlur id="blur" stdDeviation="1" edgeMode="bad"/>
        <feBlend id="blend" mode="bad"/>
        <feMorphology id="morph" operator="bad"/>
      </filter>
    </svg>
  )");

  // The invalid value is ignored, leaving color-interpolation-filters unset.
  EXPECT_EQ(QueryComponent<components::FilterComponent>(document, "#f").colorInterpolationFilters,
            std::nullopt);
  EXPECT_EQ(QueryComponent<components::FEGaussianBlurComponent>(document, "#blur").edgeMode,
            components::FEGaussianBlurComponent::EdgeMode::None);
  EXPECT_EQ(QueryComponent<components::FEBlendComponent>(document, "#blend").mode,
            components::FEBlendComponent::Mode::Normal);
  EXPECT_EQ(QueryComponent<components::FEMorphologyComponent>(document, "#morph").op,
            components::FEMorphologyComponent::Operator::Erode);
}

TEST(FilterAttributeParserTest, FilterSeparatorAndInvalidFirstNumberBranches) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="f">
        <feMorphology id="morph" radius="1 , 2 , "/>
        <feConvolveMatrix id="conv" order="4,2" kernelMatrix="1 0 0 1 0 0 1 0"/>
        <feTurbulence id="turb-bad" baseFrequency="bad"/>
        <feTurbulence id="turb-comma" baseFrequency="0.25,0.75"/>
      </filter>
    </svg>
  )");

  // Comma-and-space separators between the two radius values, plus trailing separators.
  const auto& morph = QueryComponent<components::FEMorphologyComponent>(document, "#morph");
  EXPECT_DOUBLE_EQ(morph.radiusX, 1.0);
  EXPECT_DOUBLE_EQ(morph.radiusY, 2.0);

  const auto& conv = QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv");
  EXPECT_EQ(conv.orderX, 4);
  EXPECT_EQ(conv.orderY, 2);
  EXPECT_EQ(conv.kernelUnitLength, std::nullopt);

  // An invalid first number leaves the defaults untouched.
  const auto& turbBad = QueryComponent<components::FETurbulenceComponent>(document, "#turb-bad");
  EXPECT_DOUBLE_EQ(turbBad.baseFrequencyX, 0.0);
  EXPECT_DOUBLE_EQ(turbBad.baseFrequencyY, 0.0);

  const auto& turbComma =
      QueryComponent<components::FETurbulenceComponent>(document, "#turb-comma");
  EXPECT_DOUBLE_EQ(turbComma.baseFrequencyX, 0.25);
  EXPECT_DOUBLE_EQ(turbComma.baseFrequencyY, 0.75);
}

TEST(FilterAttributeParserTest, ConvolveMatrixKernelUnitLengthAndTrailingGarbage) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter id="f">
        <feConvolveMatrix id="single" kernelUnitLength="2.5"/>
        <feConvolveMatrix id="pair" kernelUnitLength="1.5, 3"/>
        <feConvolveMatrix id="zero" kernelUnitLength="0"/>
        <feConvolveMatrix id="neg" kernelUnitLength="2 -1"/>
        <feConvolveMatrix id="extra" kernelUnitLength="1 2 3"/>
        <feConvolveMatrix id="garbage" divisor="2px" bias="0.5px" kernelUnitLength="2px"/>
      </filter>
    </svg>
  )");

  const auto& single = QueryComponent<components::FEConvolveMatrixComponent>(document, "#single");
  EXPECT_THAT(single.kernelUnitLength, testing::Optional(Vector2d(2.5, 2.5)));

  const auto& pair = QueryComponent<components::FEConvolveMatrixComponent>(document, "#pair");
  EXPECT_THAT(pair.kernelUnitLength, testing::Optional(Vector2d(1.5, 3.0)));

  const auto& zero = QueryComponent<components::FEConvolveMatrixComponent>(document, "#zero");
  EXPECT_EQ(zero.kernelUnitLength, std::nullopt);

  const auto& neg = QueryComponent<components::FEConvolveMatrixComponent>(document, "#neg");
  EXPECT_EQ(neg.kernelUnitLength, std::nullopt);

  const auto& extra = QueryComponent<components::FEConvolveMatrixComponent>(document, "#extra");
  EXPECT_EQ(extra.kernelUnitLength, std::nullopt);

  const auto& garbage = QueryComponent<components::FEConvolveMatrixComponent>(document, "#garbage");
  EXPECT_EQ(garbage.divisor, std::nullopt);
  EXPECT_DOUBLE_EQ(garbage.bias, 0.0);
  EXPECT_EQ(garbage.kernelUnitLength, std::nullopt);
}

TEST(FilterAttributeParserTest, FilterIntegerAttributesRejectNonFiniteNumbers) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <filter>
        <feConvolveMatrix id="conv" order="1e20 -1e20"
                          targetX="1e20" targetY="-1e20"/>
        <feTurbulence id="turb" numOctaves="1e20"/>
      </filter>
    </svg>
  )");

  const auto& convolve = QueryComponent<components::FEConvolveMatrixComponent>(document, "#conv");
  EXPECT_EQ(convolve.orderX, 3);
  EXPECT_EQ(convolve.orderY, 3);
  EXPECT_EQ(convolve.targetX, std::nullopt);
  EXPECT_EQ(convolve.targetY, std::nullopt);
  EXPECT_EQ(QueryComponent<components::FETurbulenceComponent>(document, "#turb").numOctaves, 1);
}

TEST(FilterAttributeParserTest, TransferFunctionsParseCommonIdentityAttributes) {
  for (const std::string tag : {"feFuncR", "feFuncG", "feFuncB", "feFuncA"}) {
    SCOPED_TRACE(tag);
    auto document = ParseSVGExperimental(
        "<svg xmlns='http://www.w3.org/2000/svg'><filter><feComponentTransfer><" + tag +
        " id='channel' class='transfer' type='linear'/></feComponentTransfer></filter></svg>");
    auto element = document.querySelector(tag);
    ASSERT_THAT(element, testing::Ne(std::nullopt));
    EXPECT_THAT(element->id().str(), testing::Eq("channel"));
    EXPECT_THAT(element->className().str(), testing::Eq("transfer"));
  }
}

TEST(FilterAttributeParserTest, FEImageElementHrefPrecedesXLinkHrefInBothOrders) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <filter>
        <feImage id="href-first" href="#href-target" xlink:href="#xlink-target"/>
        <feImage id="xlink-first" xlink:href="#xlink-target" href="#href-target"/>
        <feImage id="xlink-only" xlink:href="#xlink-target"/>
        <feImage id="empty-href" href="" xlink:href="#xlink-target"/>
      </filter>
    </svg>
  )");

  EXPECT_EQ(QueryComponent<components::FEImageComponent>(document, "#href-first").href,
            "#href-target");
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#href-first").href,
            "#href-target");
  EXPECT_EQ(QueryComponent<components::FEImageComponent>(document, "#xlink-first").href,
            "#href-target");
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#xlink-first").href,
            "#href-target");
  EXPECT_EQ(QueryComponent<components::FEImageComponent>(document, "#xlink-only").href,
            "#xlink-target");
  EXPECT_EQ(QueryComponent<components::ImageComponent>(document, "#xlink-only").href,
            "#xlink-target");
  EXPECT_EQ(QueryComponent<components::FEImageComponent>(document, "#empty-href").href, "");
  auto emptyEl = document.querySelector("#empty-href");
  ASSERT_TRUE(emptyEl.has_value());
  EXPECT_FALSE(emptyEl->entityHandle().all_of<components::ImageComponent>());
}

TEST(FilterAttributeParserTest, FilterElementHrefPrecedesXLinkHrefInBothOrders) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs>
        <filter id="href-first" href="#href-filter" xlink:href="#xlink-filter"/>
        <filter id="xlink-first" xlink:href="#xlink-filter" href="#href-filter"/>
        <filter id="xlink-only" xlink:href="#xlink-filter"/>
        <filter id="empty-href" href="" xlink:href="#xlink-filter"/>
      </defs>
    </svg>
  )");

  const auto hrefOf = [&](const char* selector) -> std::optional<RcString> {
    const auto& filter = QueryComponent<components::FilterComponent>(document, selector);
    return filter.href ? std::optional<RcString>(filter.href->href) : std::nullopt;
  };
  EXPECT_EQ(hrefOf("#href-first"), RcString("#href-filter"));
  EXPECT_EQ(hrefOf("#xlink-first"), RcString("#href-filter"));
  EXPECT_EQ(hrefOf("#xlink-only"), RcString("#xlink-filter"));
  EXPECT_EQ(hrefOf("#empty-href"), std::nullopt);
}

TEST(FilterAttributeParserTest, FilterNumberAttributesRejectInvalidAndAcceptWhitespaceAndCommas) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <filter id="f">
          <feGaussianBlur id="blur-ws" stdDeviation=" 1.5 2.5 "/>
          <feGaussianBlur id="blur-comma" stdDeviation="1,3"/>
          <feGaussianBlur id="blur-bad" stdDeviation="1 foo"/>
          <feDropShadow id="shadow-bad-1" stdDeviation="1 foo"/>
          <feDropShadow id="shadow-bad-2" stdDeviation="1 3 foo"/>
          <feDropShadow id="shadow-bad-3" stdDeviation="1 3 3"/>
          <feDropShadow id="shadow-overflow" stdDeviation="1 1e400"/>
          <feMorphology id="morph-bad-1" radius="1 foo"/>
          <feMorphology id="morph-bad-2" radius="1px"/>
          <feTurbulence id="turb-bad-1" baseFrequency=".1 foo"/>
          <feTurbulence id="turb-bad-2" baseFrequency=".1 .3 foo"/>
          <feColorMatrix id="cm-trailing-bad" values="1 0 foo"/>
          <feColorMatrix id="cm-leading-comma" values=", 1 0"/>
          <feColorMatrix id="cm-double-comma" values="1,,0"/>
          <feConvolveMatrix id="conv-bad-order-1" order="2 foo"/>
          <feConvolveMatrix id="conv-bad-order-2" order="2 2 2"/>
          <feConvolveMatrix id="conv-bad-order-3" order="2 0"/>
          <feConvolveMatrix id="conv-bad-order-4" order="2 -1"/>
          <feConvolveMatrix id="conv-bad-order-5" order="2px"/>
          <feConvolveMatrix id="conv-bad-divisor" divisor="5 foo" bias=".2 foo"/>
          <feConvolveMatrix id="conv-bad-kernel-1" kernelMatrix="1 2 foo"/>
          <feConvolveMatrix id="conv-bad-kernel-2" kernelMatrix=", 1 2"/>
          <feConvolveMatrix id="conv-bad-kernel-3" kernelMatrix="1,,2"/>
          <feComponentTransfer>
            <feFuncR id="func-leading-comma" type="table" tableValues=", 0 1"/>
            <feFuncG id="func-double-comma" type="table" tableValues="0,,1"/>
          </feComponentTransfer>
        </filter>
      </defs>
    </svg>
  )");

  using components::FEConvolveMatrixComponent;
  using components::FEDropShadowComponent;
  using components::FEGaussianBlurComponent;
  using components::FEMorphologyComponent;
  using components::FETurbulenceComponent;
  using testing::AllOf;
  using testing::DoubleEq;
  using testing::Field;

  EXPECT_THAT(QueryComponent<FEGaussianBlurComponent>(document, "#blur-ws"),
              AllOf(Field(&FEGaussianBlurComponent::stdDeviationX, DoubleEq(1.5)),
                    Field(&FEGaussianBlurComponent::stdDeviationY, DoubleEq(2.5))));
  EXPECT_THAT(QueryComponent<FEGaussianBlurComponent>(document, "#blur-comma"),
              AllOf(Field(&FEGaussianBlurComponent::stdDeviationX, DoubleEq(1.0)),
                    Field(&FEGaussianBlurComponent::stdDeviationY, DoubleEq(3.0))));
  EXPECT_THAT(QueryComponent<FEGaussianBlurComponent>(document, "#blur-bad"),
              AllOf(Field(&FEGaussianBlurComponent::stdDeviationX, DoubleEq(0.0)),
                    Field(&FEGaussianBlurComponent::stdDeviationY, DoubleEq(0.0))));

  for (const char* selector :
       {"#shadow-bad-1", "#shadow-bad-2", "#shadow-bad-3", "#shadow-overflow"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(QueryComponent<FEDropShadowComponent>(document, selector),
                AllOf(Field(&FEDropShadowComponent::stdDeviationX, DoubleEq(2.0)),
                      Field(&FEDropShadowComponent::stdDeviationY, DoubleEq(2.0))));
  }

  for (const char* selector : {"#morph-bad-1", "#morph-bad-2"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(QueryComponent<FEMorphologyComponent>(document, selector),
                AllOf(Field(&FEMorphologyComponent::radiusX, DoubleEq(0.0)),
                      Field(&FEMorphologyComponent::radiusY, DoubleEq(0.0))));
  }

  for (const char* selector : {"#turb-bad-1", "#turb-bad-2"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(QueryComponent<FETurbulenceComponent>(document, selector),
                AllOf(Field(&FETurbulenceComponent::baseFrequencyX, DoubleEq(0.0)),
                      Field(&FETurbulenceComponent::baseFrequencyY, DoubleEq(0.0))));
  }

  for (const char* selector : {"#cm-trailing-bad", "#cm-leading-comma", "#cm-double-comma"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(QueryComponent<components::FEColorMatrixComponent>(document, selector).values,
                testing::IsEmpty());
  }

  for (const char* selector : {"#conv-bad-order-1", "#conv-bad-order-2", "#conv-bad-order-3",
                               "#conv-bad-order-4", "#conv-bad-order-5"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(QueryComponent<FEConvolveMatrixComponent>(document, selector),
                AllOf(Field(&FEConvolveMatrixComponent::orderX, 3),
                      Field(&FEConvolveMatrixComponent::orderY, 3)));
  }

  EXPECT_THAT(QueryComponent<FEConvolveMatrixComponent>(document, "#conv-bad-divisor"),
              AllOf(Field(&FEConvolveMatrixComponent::divisor, std::nullopt),
                    Field(&FEConvolveMatrixComponent::bias, DoubleEq(0.0))));

  for (const char* selector : {"#conv-bad-kernel-1", "#conv-bad-kernel-2", "#conv-bad-kernel-3"}) {
    SCOPED_TRACE(selector);
    EXPECT_THAT(
        QueryComponent<components::FEConvolveMatrixComponent>(document, selector).kernelMatrix,
        testing::IsEmpty());
  }

  for (const Entity entity : document.registry().view<components::FEFuncComponent>()) {
    const auto& func = document.registry().get<components::FEFuncComponent>(entity);
    EXPECT_THAT(func.tableValues, testing::IsEmpty());
  }
}

TEST(FilterAttributeParserTest, AutoSizeIsInvalidOnFilterElements) {
  for (const std::string_view element :
       {R"(<filter width="auto"/>)", R"(<filter><feFlood width="auto"/></filter>)"}) {
    SCOPED_TRACE(element);
    ParseWarningSink warnings;
    auto maybeDocument = SVGParser::ParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg">)" + std::string(element) + "</svg>", warnings);
    ASSERT_THAT(maybeDocument, NoParseError());
    EXPECT_THAT(warnings.warnings(), testing::SizeIs(1));
  }
}

}  // namespace donner::svg::parser
