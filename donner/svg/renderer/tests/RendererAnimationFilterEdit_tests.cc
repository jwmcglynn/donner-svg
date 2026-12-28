/// @file
/// Filter animations read and edited through the classes of the filter elements.
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <string_view>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGFEFloodElement.h"
#include "donner/svg/SVGFEGaussianBlurElement.h"
#include "donner/svg/SVGFEOffsetElement.h"
#include "donner/svg/SVGFilterElement.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

/// Parse an animated fragment through the default parser on a 16x16 canvas.
SVGDocument parseAnimated(std::string_view fragment) {
  parser::SVGParser::Options options;
  return instantiateSubtree(fragment, options, Vector2i(16, 16));
}

/// A `<set>` of \p attributeName to \p value on the parent element for the first two seconds.
std::string SetTo(std::string_view attributeName, std::string_view value) {
  return "<set attributeName='" + std::string(attributeName) + "' to='" + std::string(value) +
         "' dur='2s'/>";
}

/// The component \p T of the element \p id, or an empty one if the element does not have it.
template <typename T>
T ElementComponent(SVGDocument& document, std::string_view id) {
  const T* component = document.querySelector("#" + std::string(id))->entityHandle().try_get<T>();
  return component ? *component : T{};
}

/// \p keyword between two CSS comments.
std::string WithComments(std::string_view keyword) {
  return "/* a */ " + std::string(keyword) + "/**/";
}

/// \p keyword with its first letter written as a CSS escape.
std::string WithEscape(std::string_view keyword) {
  std::ostringstream result;
  result << '\\' << std::hex << static_cast<int>(keyword.front()) << ' ' << keyword.substr(1);
  return result.str();
}

void ExpectAuthoredFilterGetters(SVGDocument& document) {
  const auto filter = document.querySelector("#flt")->cast<SVGFilterElement>();
  EXPECT_THAT(filter.x(), LengthIs(1.0, Lengthd::Unit::None));
  EXPECT_THAT(filter.y(), LengthIs(2.0, Lengthd::Unit::None));
  EXPECT_THAT(filter.width(), LengthIs(12.0, Lengthd::Unit::None));
  EXPECT_THAT(filter.height(), LengthIs(14.0, Lengthd::Unit::None));
  EXPECT_EQ(filter.filterUnits(), FilterUnits::UserSpaceOnUse);
  EXPECT_EQ(filter.primitiveUnits(), PrimitiveUnits::ObjectBoundingBox);

  const auto feOffset = document.querySelector("#feoff")->cast<SVGFEOffsetElement>();
  EXPECT_THAT(feOffset.x(), LengthIs(1.0, Lengthd::Unit::None));
  EXPECT_THAT(feOffset.y(), LengthIs(2.0, Lengthd::Unit::None));
  EXPECT_THAT(feOffset.width(), LengthIs(8.0, Lengthd::Unit::None));
  EXPECT_THAT(feOffset.height(), LengthIs(9.0, Lengthd::Unit::None));
  EXPECT_THAT(feOffset.result(), testing::Optional(testing::Eq(RcString("baseOff"))));
  EXPECT_DOUBLE_EQ(feOffset.dx(), 1.0);
  EXPECT_DOUBLE_EQ(feOffset.dy(), 2.0);

  const auto feBlur = document.querySelector("#feblur")->cast<SVGFEGaussianBlurElement>();
  EXPECT_THAT(feBlur.result(), testing::Optional(testing::Eq(RcString("baseBlur"))));
  EXPECT_DOUBLE_EQ(feBlur.stdDeviationX(), 1.0);
  EXPECT_DOUBLE_EQ(feBlur.stdDeviationY(), 2.0);
}

TEST(RendererAnimationFilterGetters, FilterGettersReturnTheAuthoredValueAtEveryTime) {
  auto document = parseAnimated(R"svg(
    <filter id="flt" x="1" y="2" width="12" height="14" filterUnits="userSpaceOnUse"
            primitiveUnits="objectBoundingBox">
      <set attributeName="x" to="3" dur="2s"/>
      <set attributeName="y" to="4" dur="2s"/>
      <set attributeName="width" to="8" dur="2s"/>
      <set attributeName="height" to="10" dur="2s"/>
      <set attributeName="filterUnits" to="objectBoundingBox" dur="2s"/>
      <set attributeName="primitiveUnits" to="userSpaceOnUse" dur="2s"/>
      <feOffset id="feoff" x="1" y="2" width="8" height="9" dx="1" dy="2" result="baseOff">
        <set attributeName="x" to="3" dur="2s"/>
        <set attributeName="y" to="4" dur="2s"/>
        <set attributeName="width" to="10" dur="2s"/>
        <set attributeName="height" to="11" dur="2s"/>
        <set attributeName="dx" to="5" dur="2s"/>
        <set attributeName="dy" to="6" dur="2s"/>
        <set attributeName="result" to="animOff" dur="2s"/>
      </feOffset>
      <feGaussianBlur id="feblur" stdDeviation="1 2" result="baseBlur">
        <set attributeName="stdDeviation" to="4 5" dur="2s"/>
        <set attributeName="result" to="animBlur" dur="2s"/>
      </feGaussianBlur>
    </filter>)svg");
  for (const double time : {0.0, 1.0, 3.0}) {
    SCOPED_TRACE(time);
    document.setTime(time);
    ExpectAuthoredFilterGetters(document);
    (void)RendererTestUtils::renderToAsciiImage(document);
    ExpectAuthoredFilterGetters(document);
  }
}

TEST(RendererAnimationFilterEdit, SetterDuringPlaybackSurvivesTheAnimation) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filter effects are not compiled into this renderer";
  }
  auto document = parseAnimated(R"svg(
    <defs><filter id="f" filterUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
      <feOffset id="s" dx="0"><set attributeName="dx" to="4" dur="1s"/></feOffset>
    </filter></defs><rect width="4" height="16" fill="black" filter="url(#f)"/>)svg");
  document.setTime(0.5);
  (void)RendererTestUtils::renderToAsciiImage(document);
  document.querySelector("#s")->cast<SVGFEOffsetElement>().setOffset(12, 0);
  document.setTime(2);
  EXPECT_THAT(RendererTestUtils::renderToAsciiImage(document).generated,
              testing::StartsWith("............@@@@"));
}

TEST(RendererAnimationFilterEdit, SetterWithThePresentedValueSetsTheBaseValue) {
  auto document = parseAnimated(
      "<filter><feOffset id='offset' dx='0'><set attributeName='dx' to='4' dur='1s'/></feOffset>"
      "</filter>");
  document.setTime(0.5);
  (void)RendererTestUtils::renderToAsciiImage(document);
  auto offset = document.querySelector("#offset")->cast<SVGFEOffsetElement>();
  offset.setOffset(4, 0);
  document.setTime(2);
  (void)RendererTestUtils::renderToAsciiImage(document);
  EXPECT_EQ(offset.dx(), 4);
}

TEST(RendererAnimationFilterEdit, FilterAndPrimitiveAnimateTogether) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filters are disabled in this configuration";
  }
  auto filterDoc = parseAnimated(R"svg(
    <defs>
      <filter id="flt" x="0" y="0" width="4" height="16" filterUnits="userSpaceOnUse">
        <set attributeName="width" to="16" dur="2s"/>
        <feOffset id="off" dx="0" dy="0">
          <set attributeName="dx" to="6" dur="2s"/>
        </feOffset>
      </filter>
    </defs>
    <rect x="0" y="0" width="6" height="16" fill="black" filter="url(#flt)"/>)svg");
  const auto filter = filterDoc.querySelector("#flt")->cast<SVGFilterElement>();
  const auto feOffset = filterDoc.querySelector("#off")->cast<SVGFEOffsetElement>();
  filterDoc.setTime(1.0);
  auto expectedFilter =
      parseAnimated(R"svg(<rect x="6" y="0" width="6" height="16" fill="black"/>)svg");
  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(filterDoc), RenderDocumentWithActiveBackend(expectedFilter),
      "animated-filter-offset-active", editor::tests::PixelmatchIdentityParams());
  EXPECT_THAT(filter.width(), LengthIs(4.0, Lengthd::Unit::None));
  EXPECT_DOUBLE_EQ(feOffset.dx(), 0.0);
}

TEST(RendererAnimationFilterEdit, ToOnlyAnimationStartsAtTheTypedRegion) {
  if (!ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    GTEST_SKIP() << "Filters are disabled in this configuration";
  }
  const std::string prefix =
      "<defs><filter id='f' filterUnits='userSpaceOnUse' x='0' y='0' width='16' height='16'>"
      "<feFlood id='p' flood-color='red' x='0' y='0' height='16'";
  const std::string suffix = "/></filter></defs><rect width='16' height='16' filter='url(#f)'/>";
  auto document =
      instantiateSubtree(prefix + " width='4'" + suffix +
                             "<animate href='#p' attributeName='width' to='12' dur='2s'/>",
                         parser::SVGParser::Options(), Vector2i(16, 16));
  document.querySelector("#p")->cast<SVGFEFloodElement>().setWidth(Lengthd(8));
  auto expected = instantiateSubtree(prefix + " width='10'" + suffix, parser::SVGParser::Options(),
                                     Vector2i(16, 16));
  document.setTime(1);
  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(document), RenderDocumentWithActiveBackend(expected),
      "filter-primitive-typed-region", editor::tests::PixelmatchIdentityParams());
}

TEST(RendererAnimationFilterValues, AcceptCssTokens) {
  using namespace components;
  using testing::ElementsAre;
  using testing::Optional;
  for (const auto spell : {&WithComments, &WithEscape}) {
    SCOPED_TRACE(spell("wrap"));
    const auto set = [&](std::string_view name, std::string_view keyword) {
      return SetTo(name, spell(keyword));
    };
    auto document =
        parseAnimated("<filter><feGaussianBlur id='blur'>" + set("edgeMode", "wrap") +
                      "</feGaussianBlur><feColorMatrix id='matrix'>" + set("type", "saturate") +
                      "</feColorMatrix><feComposite id='composite'>" + set("operator", "xor") +
                      "</feComposite><feBlend id='blend'>" + set("mode", "screen") +
                      "</feBlend><feConvolveMatrix id='convolve'>" + set("preserveAlpha", "true") +
                      "</feConvolveMatrix><feTurbulence id='turbulence'>" +
                      set("stitchTiles", "stitch") + "</feTurbulence><feDisplacementMap id='map'>" +
                      set("xChannelSelector", "G") + "</feDisplacementMap></filter>");
    document.setTime(1);
    (void)RendererTestUtils::renderToAsciiImage(document);

    EXPECT_THAT(ElementComponent<AnimatedFEGaussianBlurComponent>(document, "blur").edgeMode,
                Optional(FilterEdgeMode::Wrap));
    EXPECT_THAT(ElementComponent<AnimatedFEColorMatrixComponent>(document, "matrix").type,
                Optional(ColorMatrixType::Saturate));
    EXPECT_THAT(ElementComponent<AnimatedFECompositeComponent>(document, "composite").op,
                Optional(CompositeOperator::Xor));
    EXPECT_THAT(ElementComponent<AnimatedFEBlendComponent>(document, "blend").mode,
                Optional(MixBlendMode::Screen));
    EXPECT_THAT(
        ElementComponent<AnimatedFEConvolveMatrixComponent>(document, "convolve").preserveAlpha,
        Optional(true));
    EXPECT_THAT(ElementComponent<AnimatedFETurbulenceComponent>(document, "turbulence").stitchTiles,
                Optional(true));
    EXPECT_THAT(
        ElementComponent<AnimatedFEDisplacementMapComponent>(document, "map").xChannelSelector,
        Optional(FEDisplacementMapComponent::Channel::G));
  }

  auto document = parseAnimated(
      "<filter><feGaussianBlur id='blur'>" + SetTo("stdDeviation", "/**/1/**/2/**/") +
      "</feGaussianBlur><feOffset id='offset'>" + SetTo("dx", "/**/3") + SetTo("dy", "4/**/5") +
      "</feOffset><feColorMatrix id='matrix'>" + SetTo("values", "/**/6/* 1 */7/* open") +
      "</feColorMatrix><feMorphology id='morphology'>" + SetTo("radius", "8/**/ 9") +
      "</feMorphology><feTurbulence id='turbulence'>" + SetTo("numOctaves", "/**/3/**/") +
      "</feTurbulence></filter>");
  document.setTime(1);
  (void)RendererTestUtils::renderToAsciiImage(document);

  EXPECT_THAT(ElementComponent<AnimatedFEGaussianBlurComponent>(document, "blur").stdDeviation,
              Optional(Vector2d(1, 2)));
  const auto offset = ElementComponent<AnimatedFEOffsetComponent>(document, "offset");
  EXPECT_THAT(offset.dx, Optional(3.0));
  EXPECT_THAT(offset.dy, testing::Eq(std::nullopt)) << "Two numbers are not one value";
  EXPECT_THAT(ElementComponent<AnimatedFEColorMatrixComponent>(document, "matrix").values,
              Optional(ElementsAre(6.0, 7.0)));
  EXPECT_THAT(ElementComponent<AnimatedFEMorphologyComponent>(document, "morphology").radius,
              Optional(Vector2d(8, 9)));
  EXPECT_THAT(ElementComponent<AnimatedFETurbulenceComponent>(document, "turbulence").numOctaves,
              Optional(3));
}

}  // namespace
}  // namespace donner::svg
