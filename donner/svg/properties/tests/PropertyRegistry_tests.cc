#include "donner/svg/properties/PropertyRegistry.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/css/CSS.h"
#include "donner/css/Serialize.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/components/layout/TransformComponent.h"

namespace donner::svg {

using css::Color;
using css::ComponentValue;
using css::Declaration;
using css::RGBA;
using css::Specificity;
using css::Token;

using testing::Contains;
using testing::Eq;
using testing::Ge;
using testing::Ne;
using testing::Optional;

namespace {

MATCHER_P2(LengthValueIs, value, unit, "") {
  return testing::ExplainMatchResult(LengthIs(testing::DoubleEq(value), Eq(unit)), arg,
                                     result_listener);
}

MATCHER_P(StrokeDasharrayIs, expected, "") {
  if (arg.size() != expected.size()) {
    *result_listener << "size is " << arg.size();
    return false;
  }

  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (arg[i] != expected[i]) {
      *result_listener << "dasharray[" << i << "] is " << testing::PrintToString(arg[i]);
      return false;
    }
  }

  return true;
}

MATCHER_P(FilterReferenceIs, href, "") {
  if (!arg.template is<FilterEffect::ElementReference>()) {
    *result_listener << "filter effect is " << testing::PrintToString(arg);
    return false;
  }

  return testing::ExplainMatchResult(Eq(Reference(href)),
                                     arg.template get<FilterEffect::ElementReference>().reference,
                                     result_listener);
}

MATCHER_P2(FilterBlurIs, value, unit, "") {
  if (!arg.template is<FilterEffect::Blur>()) {
    *result_listener << "filter effect is " << testing::PrintToString(arg);
    return false;
  }

  const auto& blur = arg.template get<FilterEffect::Blur>();
  return testing::ExplainMatchResult(LengthValueIs(value, unit), blur.stdDeviationX,
                                     result_listener) &&
         testing::ExplainMatchResult(LengthValueIs(value, unit), blur.stdDeviationY,
                                     result_listener);
}

#define DONNER_FILTER_AMOUNT_MATCHER(name, effect_type)                                          \
  MATCHER_P(name, expected, "") {                                                                \
    if (!arg.template is<effect_type>()) {                                                       \
      *result_listener << "filter effect is " << testing::PrintToString(arg);                    \
      return false;                                                                              \
    }                                                                                            \
                                                                                                 \
    return testing::ExplainMatchResult(testing::DoubleEq(expected),                              \
                                       arg.template get<effect_type>().amount, result_listener); \
  }

DONNER_FILTER_AMOUNT_MATCHER(FilterBrightnessIs, FilterEffect::Brightness)
DONNER_FILTER_AMOUNT_MATCHER(FilterContrastIs, FilterEffect::Contrast)
DONNER_FILTER_AMOUNT_MATCHER(FilterGrayscaleIs, FilterEffect::Grayscale)
DONNER_FILTER_AMOUNT_MATCHER(FilterInvertIs, FilterEffect::Invert)
DONNER_FILTER_AMOUNT_MATCHER(FilterOpacityIs, FilterEffect::FilterOpacity)
DONNER_FILTER_AMOUNT_MATCHER(FilterSaturateIs, FilterEffect::Saturate)
DONNER_FILTER_AMOUNT_MATCHER(FilterSepiaIs, FilterEffect::Sepia)

#undef DONNER_FILTER_AMOUNT_MATCHER

MATCHER_P2(FilterHueRotateIs, expected, tolerance, "") {
  if (!arg.template is<FilterEffect::HueRotate>()) {
    *result_listener << "filter effect is " << testing::PrintToString(arg);
    return false;
  }

  return testing::ExplainMatchResult(testing::DoubleNear(expected, tolerance),
                                     arg.template get<FilterEffect::HueRotate>().angleDegrees,
                                     result_listener);
}

MATCHER_P4(FilterDropShadowIs, offsetX, offsetY, stdDeviation, color, "") {
  if (!arg.template is<FilterEffect::DropShadow>()) {
    *result_listener << "filter effect is " << testing::PrintToString(arg);
    return false;
  }

  const auto& shadow = arg.template get<FilterEffect::DropShadow>();
  return testing::ExplainMatchResult(Eq(offsetX), shadow.offsetX, result_listener) &&
         testing::ExplainMatchResult(Eq(offsetY), shadow.offsetY, result_listener) &&
         testing::ExplainMatchResult(Eq(stdDeviation), shadow.stdDeviation, result_listener) &&
         testing::ExplainMatchResult(Eq(color), shadow.color, result_listener);
}

}  // namespace

TEST(PropertyRegistryTest, KeywordValuesExposeSupportedSpellings) {
  EXPECT_THAT(PropertyRegistry::keywordValues("stroke-linecap"),
              testing::ElementsAre("butt", "round", "square"));
  EXPECT_THAT(PropertyRegistry::keywordValues("font-size"), testing::Contains("larger"));
  EXPECT_THAT(PropertyRegistry::keywordValues("font-weight"), testing::Contains("bolder"));
  EXPECT_THAT(PropertyRegistry::keywordValues("cursor"), testing::Contains("crosshair"));
  EXPECT_THAT(PropertyRegistry::keywordValues("display"),
              testing::AllOf(testing::Contains("flow-root"), testing::Contains("inline-flex"),
                             testing::Not(testing::Contains("-webkit-box"))));
  EXPECT_THAT(PropertyRegistry::keywordValues("fill"),
              testing::ElementsAre("none", "context-fill", "context-stroke"));
  EXPECT_THAT(PropertyRegistry::keywordValues("stroke"),
              testing::ElementsAreArray(PropertyRegistry::keywordValues("fill")));
  EXPECT_THAT(PropertyRegistry::keywordValues("white-space"), testing::Contains("pre-wrap"));
  EXPECT_THAT(PropertyRegistry::keywordValues("word-wrap"), testing::Contains("anywhere"));
  EXPECT_THAT(PropertyRegistry::keywordValues("vertical-align"),
              testing::UnorderedElementsAre("baseline", "text-bottom", "alphabetic", "ideographic",
                                            "middle", "central", "mathematical", "text-top", "sub",
                                            "super", "top", "center", "bottom", "first", "last"));
  EXPECT_THAT(PropertyRegistry::keywordValues("opacity"), testing::IsEmpty());
  EXPECT_THAT(PropertyRegistry::keywordValues("--custom"), testing::IsEmpty());
  EXPECT_THAT(PropertyRegistry::keywordValues("unknown"), testing::IsEmpty());
}

TEST(PropertyRegistryTest, EveryAdvertisedKeywordParsesForItsProperty) {
  std::size_t advertised = 0;
  for (std::string_view name : PropertyRegistry::propertyNames()) {
    for (std::string_view keyword : PropertyRegistry::keywordValues(name)) {
      SCOPED_TRACE(std::string(name) + ": " + std::string(keyword));
      const auto declarations =
          css::CSS::ParseStyleAttribute(std::string(name) + ": " + std::string(keyword));
      ASSERT_THAT(declarations, testing::SizeIs(1));
      PropertyRegistry properties;
      EXPECT_THAT(properties.parseProperty(declarations.front(), Specificity()), Eq(std::nullopt));
      ++advertised;
    }
  }
  EXPECT_GT(advertised, 100u);
}

TEST(PropertyRegistry, ResolveColorUsesColorForCurrentColor) {
  const Color currentColor{Color::CurrentColor()};
  PropertyRegistry registry;
  EXPECT_THAT(registry.resolveColor(currentColor), Eq(RGBA(0, 0, 0, 0xFF)));

  registry.color.set(Color(RGBA(0, 0, 0xFF, 0x80)), Specificity::FromABC(0, 0, 1));
  EXPECT_THAT(registry.resolveColor(currentColor), Eq(RGBA(0, 0, 0xFF, 0x80)));
  EXPECT_THAT(registry.resolveColor(Color(RGBA(0xFF, 0, 0, 0x40))), Eq(RGBA(0xFF, 0, 0, 0x40)));

  registry.color.set(currentColor, Specificity::FromABC(0, 0, 1));
  EXPECT_THAT(registry.resolveColor(currentColor), Eq(RGBA(0, 0, 0, 0xFF)));
}

TEST(PropertyRegistry, Set) {
  PropertyRegistry registry;
  EXPECT_GE(registry.numProperties(), 0);
  EXPECT_EQ(registry.numPropertiesSet(), 0);

  registry.color.set(Color(RGBA(0xFF, 0, 0, 0xFF)), Specificity::FromABC(0, 0, 1));
  EXPECT_EQ(registry.numPropertiesSet(), 1);

  // Test printing to string.
  EXPECT_THAT(registry, ToStringIs(R"(PropertyRegistry {
  color: rgba(255, 0, 0, 255) (set) @ Specificity(0, 0, 1)
}
)"));
}

// Clearing a presentation attribute removes only the declaration it made: a `style` declaration of
// the same property stays, a resource color keeps its inline value, and names that are not stored
// in the registry report false.
TEST(PropertyRegistry, ClearPresentationAttributeRemovesOnlyItsDeclaration) {
  using Clear = PropertyRegistry::PresentationAttributeClear;
  PropertyRegistry registry;
  EXPECT_EQ(registry.clearPresentationAttribute("color"), Clear::NotSet);
  ASSERT_THAT(registry.parsePresentationAttribute("color", "red"), ParseResultIs(true));
  EXPECT_EQ(registry.clearPresentationAttribute("color"), Clear::Cleared);
  EXPECT_FALSE(registry.color.isSpecified());

  ASSERT_THAT(registry.parsePresentationAttribute("color", "red"), ParseResultIs(true));
  ASSERT_TRUE(registry.parseStyle("color: lime"));
  EXPECT_EQ(registry.clearPresentationAttribute("color"), Clear::NotSet);
  EXPECT_THAT(registry.color.get(), Optional(css::Color(css::RGBA::RGB(0, 255, 0))));

  ASSERT_THAT(registry.parsePresentationAttribute("flood-color", "red"), ParseResultIs(true));
  EXPECT_EQ(registry.clearPresentationAttribute("flood-color"), Clear::Cleared);
  EXPECT_FALSE(registry.floodColor.isSpecified());
  ASSERT_THAT(registry.parsePresentationAttribute("flood-color", "red"), ParseResultIs(true));
  ASSERT_TRUE(registry.parseStyle("flood-color: lime"));
  EXPECT_EQ(registry.clearPresentationAttribute("flood-color"), Clear::Cleared);
  EXPECT_THAT(registry.floodColor.get(), Optional(css::Color(css::RGBA::RGB(0, 255, 0))));

  EXPECT_EQ(registry.clearPresentationAttribute("transform"), Clear::NotStored);
  EXPECT_EQ(registry.clearPresentationAttribute("cx"), Clear::NotStored);
}

/// Names of the properties specified in \p registry.
std::vector<std::string_view> SpecifiedProperties(const PropertyRegistry& registry) {
  std::vector<std::string_view> names;
  const auto properties = registry.allProperties();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto i) {
    if (std::get<i.value>(properties).isSpecified()) {
      names.push_back(std::get<i.value>(properties).name);
    }
  });
  return names;
}

// Every presentation attribute stored as a property clears everything it writes, including the
// longhands of a shorthand and the target of an alias, so no written property is left behind.
TEST(PropertyRegistry, ClearPresentationAttributeCoversEveryWrittenProperty) {
  for (const std::string_view name : PropertyRegistry::propertyNames()) {
    if (!PropertyRegistry::isPresentationAttributeName(name)) {
      continue;
    }
    SCOPED_TRACE(name);
    PropertyRegistry registry;
    ASSERT_THAT(registry.parsePresentationAttribute(name, "inherit"), ParseResultIs(true));
    ASSERT_THAT(SpecifiedProperties(registry), testing::Not(testing::IsEmpty()));
    EXPECT_EQ(registry.clearPresentationAttribute(name),
              PropertyRegistry::PresentationAttributeClear::Cleared);
    EXPECT_THAT(SpecifiedProperties(registry), testing::IsEmpty());
  }
}

TEST(PropertyRegistry, ClearPresentationAttributeClearsShorthandLonghands) {
  PropertyRegistry registry;
  ASSERT_THAT(registry.parsePresentationAttribute("text-decoration", "overline wavy red"),
              ParseResultIs(true));
  EXPECT_EQ(registry.clearPresentationAttribute("text-decoration"),
            PropertyRegistry::PresentationAttributeClear::Cleared);
  EXPECT_THAT(SpecifiedProperties(registry), testing::IsEmpty());
}

TEST(PropertyRegistry, PropertyNamesExposeCssRegistryKeys) {
  EXPECT_THAT(PropertyRegistry::propertyNames().subspan(0, 3),
              testing::ElementsAre(std::string_view("color"), std::string_view("flood-color"),
                                   std::string_view("stop-color")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("fill")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("flood-color")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("stop-color")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("lighting-color")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("mix-blend-mode")));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("marker")));

  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeName("fill"));
  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeName("transform-box"));
  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeName("transform-origin"));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("mix-blend-mode"));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("marker"));
}

TEST(PropertyRegistry, SupportedPropertyNamesAddTheNamesOfOtherSystems) {
  const auto stored = PropertyRegistry::propertyNames();
  std::vector<std::string_view> expected(stored.begin(), stored.end());
  expected.insert(expected.end(), {"cx", "cy", "d", "flood-opacity", "height", "r", "rx", "ry",
                                   "stop-opacity", "transform", "width", "x", "y"});
  std::ranges::sort(expected);
  EXPECT_THAT(PropertyRegistry::supportedPropertyNames(), testing::ElementsAreArray(expected));
}

/// Names of the stored values that a property sets.
std::set<std::string_view> ValuesSetBy(std::string_view name) {
  PropertyRegistry registry;
  registry.parseStyle(std::string(name) + ": initial");
  std::set<std::string_view> result;
  const auto addIfSet = [&result](const auto& property) {
    if (property.isSpecified()) {
      result.insert(property.name);
    }
  };
  std::apply([&addIfSet](const auto&... property) { (addIfSet(property), ...); },
             registry.allProperties());
  return result;
}

/// The table must know each property whose values another property sets too.
TEST(PropertyRegistry, LonghandsOfAShorthandSetItsValues) {
  std::map<std::string_view, std::set<std::string_view>> values;
  for (const std::string_view name : PropertyRegistry::supportedPropertyNames()) {
    values[name] = ValuesSetBy(name);
  }
  const auto isLonghand = [](std::string_view longhand, std::string_view shorthand) {
    return std::ranges::find(PropertyRegistry::longhandsOf(shorthand), longhand) !=
           PropertyRegistry::longhandsOf(shorthand).end();
  };
  for (const auto& [shorthand, all] : values) {
    for (const std::string_view longhand : PropertyRegistry::longhandsOf(shorthand)) {
      EXPECT_THAT(values[longhand], testing::Not(testing::IsEmpty())) << longhand;
      EXPECT_THAT(all, testing::IsSupersetOf(values[longhand])) << shorthand << ", " << longhand;
    }
    // Properties whose values this one sets too, and those that the table connects with this one.
    std::set<std::string_view> parts;
    std::set<std::string_view> related;
    for (const auto& [other, some] : values) {
      if (other != shorthand && !some.empty() && std::ranges::includes(all, some)) {
        parts.insert(other);
      }
      if (isLonghand(other, shorthand) || isLonghand(shorthand, other)) {
        related.insert(other);
      }
    }
    EXPECT_THAT(related, testing::IsSupersetOf(parts)) << shorthand;
  }
}

/// Scripts get one accessor for each name, so a name must not be in two of the lists.
TEST(PropertyRegistry, SupportedPropertyNamesAreUnique) {
  const auto names = PropertyRegistry::supportedPropertyNames();
  const auto duplicate = std::ranges::adjacent_find(names);
  EXPECT_THAT(duplicate, Eq(names.end())) << *duplicate << " is there twice";
}

TEST(PropertyRegistry, IsSupportedPropertyName) {
  for (const std::string_view name : PropertyRegistry::supportedPropertyNames()) {
    EXPECT_TRUE(PropertyRegistry::isSupportedPropertyName(name)) << name;
  }
  for (const std::string_view name : {"", "a", "c", "cxx", "strok", "zz", "--cx", "CX"}) {
    EXPECT_FALSE(PropertyRegistry::isSupportedPropertyName(name)) << name;
  }
}

TEST(PropertyRegistry, EverySupportedPropertyNameHasASupportedDeclaration) {
  for (const std::string_view name : PropertyRegistry::supportedPropertyNames()) {
    SCOPED_TRACE(name);
    const auto declarations = css::CSS::ParseStyleAttribute(std::string(name) + ": inherit");
    ASSERT_THAT(declarations, testing::SizeIs(1));
    EXPECT_TRUE(PropertyRegistry::supportsDeclaration(declarations.front()));
  }
}

TEST(Property, GetStoredValueOnlyReturnsExplicitConcreteValue) {
  Property<int> property("integer", []() -> std::optional<int> { return 5; });
  EXPECT_EQ(property.get(), 5);
  EXPECT_EQ(property.getStoredValue(), nullptr);

  property.set(7, Specificity::FromABC(0, 1, 0));
  ASSERT_NE(property.getStoredValue(), nullptr);
  EXPECT_EQ(*property.getStoredValue(), 7);

  property.set(std::optional<int>(), Specificity::FromABC(0, 1, 0));
  EXPECT_EQ(property.get(), std::nullopt);
  EXPECT_EQ(property.getStoredValue(), nullptr);

  property.set(PropertyState::Inherit, Specificity::FromABC(0, 1, 0));
  EXPECT_EQ(property.getStoredValue(), nullptr);
}

TEST(Property, InheritFromCoversStateAndSpecificityBranches) {
  using InheritingProperty = Property<int, PropertyCascade::Inherit>;

  InheritingProperty parent("integer");
  parent.set(10, Specificity::FromABC(0, 2, 0));

  {
    InheritingProperty child("integer");
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 10);
    EXPECT_EQ(inherited.state, PropertyState::Set);
  }

  {
    InheritingProperty child("integer");
    child.set(PropertyState::Inherit, Specificity::FromABC(0, 0, 1));
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 10);
    EXPECT_EQ(inherited.specificity, Specificity::FromABC(0, 0, 1));
  }

  {
    InheritingProperty child("integer");
    child.set(PropertyState::ExplicitUnset, Specificity::FromABC(0, 0, 1));
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 10);
  }

  {
    InheritingProperty child("integer");
    child.set(1, Specificity::FromABC(0, 1, 0));
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 1);
    EXPECT_EQ(inherited.specificity, Specificity::FromABC(0, 1, 0));
  }

  {
    InheritingProperty child("integer", []() -> std::optional<int> { return 5; });
    child.set(PropertyState::ExplicitInitial, Specificity::FromABC(0, 1, 0));
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 5);
    EXPECT_EQ(inherited.state, PropertyState::ExplicitInitial);
    EXPECT_EQ(inherited.specificity, Specificity::FromABC(0, 1, 0));
  }

  {
    InheritingProperty child("integer");
    child.set(1, Specificity::FromABC(0, 3, 0));
    const InheritingProperty inherited = child.inheritFrom(parent);
    EXPECT_EQ(inherited.get(), 1);
    EXPECT_EQ(inherited.specificity, Specificity::FromABC(0, 3, 0));
  }

  {
    InheritingProperty unspecifiedParent("integer");
    InheritingProperty child("integer");
    const InheritingProperty inherited = child.inheritFrom(unspecifiedParent);
    EXPECT_EQ(inherited.get(), std::nullopt);
  }

  {
    InheritingProperty child("integer");
    const InheritingProperty inherited = child.inheritFrom(parent, PropertyInheritOptions::NoPaint);
    EXPECT_EQ(inherited.get(), 10);
  }
}

TEST(Property, InheritFromUnresolvedInheritParentUsesInitialValue) {
  using InheritingProperty = Property<int, PropertyCascade::Inherit>;

  // A root element's `inherit` has no ancestor to resolve against and keeps the Inherit state.
  InheritingProperty rootParent("integer", []() -> std::optional<int> { return 7; });
  rootParent.set(PropertyState::Inherit, Specificity::FromABC(0, 1, 0));

  // Distinct initial values show the child takes the value the parent reports, not its own.
  InheritingProperty child("integer", []() -> std::optional<int> { return 5; });
  const InheritingProperty inherited = child.inheritFrom(rootParent);
  EXPECT_EQ(inherited.get(), 7);
  EXPECT_EQ(inherited.state, PropertyState::Set);
}

TEST(Property, NonInheritingPropertyOnlyInheritsExplicitInheritState) {
  Property<int> parent("integer");
  parent.set(10, Specificity::FromABC(0, 2, 0));

  Property<int> child("integer");
  EXPECT_EQ(child.inheritFrom(parent).get(), std::nullopt);

  child.set(PropertyState::Inherit, Specificity::FromABC(0, 1, 0));
  const Property<int> inherited = child.inheritFrom(parent);
  EXPECT_EQ(inherited.get(), 10);
  EXPECT_EQ(inherited.specificity, Specificity::FromABC(0, 1, 0));
}

TEST(Property, OstreamOutputCoversAllStates) {
  Property<int> property("integer");
  EXPECT_THAT(property, ToStringIs("integer: (not set)"));

  property.set(7, Specificity::FromABC(0, 1, 0));
  EXPECT_THAT(property, ToStringIs("integer: 7 (set) @ Specificity(0, 1, 0)"));

  property.set(std::optional<int>(), Specificity::FromABC(0, 1, 0));
  EXPECT_THAT(property, ToStringIs("integer: nullopt (set) @ Specificity(0, 1, 0)"));

  property.set(PropertyState::Inherit, Specificity::FromABC(0, 1, 0));
  EXPECT_THAT(property, ToStringIs("integer: (inherit) @ Specificity(0, 1, 0)"));

  property.set(PropertyState::ExplicitInitial, Specificity::FromABC(0, 1, 0));
  EXPECT_THAT(property, ToStringIs("integer: (explicit initial) @ Specificity(0, 1, 0)"));

  property.set(PropertyState::ExplicitUnset, Specificity::FromABC(0, 1, 0));
  EXPECT_THAT(property, ToStringIs("integer: (explicit unset) @ Specificity(0, 1, 0)"));
}

TEST(PropertyRegistry, ParseDeclaration) {
  css::Declaration declaration("color", {ComponentValue(Token(Token::Ident("lime"), 0))});

  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()), Eq(std::nullopt));
  EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0, 0xFF, 0, 0xFF))));

  // Test printing to string.
  EXPECT_THAT(registry, ToStringIs(R"(PropertyRegistry {
  color: rgba(0, 255, 0, 255) (set) @ Specificity(0, 0, 0)
}
)"));
}

TEST(PropertyRegistry, ComplexPropertyBytesIncludesUnparsedComponentTrees) {
  std::string style = "transform:";
  for (std::size_t i = 0; i < 1024; ++i) {
    style += "translate(1px) ";
  }

  PropertyRegistry registry;
  registry.parseStyle(style);

  ASSERT_THAT(registry.unparsedProperties, testing::SizeIs(1));
  EXPECT_GT(registry.complexPropertyBytes(), 1024 * sizeof(ComponentValue));
}

TEST(PropertyRegistry, EqualityComparesValuesStatesSpecificityAndUnparsedDeclarations) {
  constexpr std::string_view kStyle =
      "fill: red; stroke-dasharray: 1 2; font-family: serif; transform-origin: 1px 2px; "
      "transform: translate(1px)";
  PropertyRegistry base;
  base.parseStyle(kStyle);
  ASSERT_THAT(base.unparsedProperties, testing::SizeIs(1));
  EXPECT_THAT(PropertyRegistry(base), Eq(base));

  std::vector<std::pair<std::string_view, PropertyRegistry>> variants;
  variants.emplace_back("fill value", base);
  variants.back().second.fill.set(PaintServer::Solid(Color(RGBA(0, 0, 0xFF, 0xFF))), Specificity());
  variants.emplace_back("fill specificity", base);
  variants.back().second.fill.set(PaintServer::Solid(Color(RGBA(0xFF, 0, 0, 0xFF))),
                                  Specificity::FromABC(1, 0, 0));
  variants.emplace_back("fill state", base);
  variants.back().second.fill.set(PropertyState::Inherit, Specificity());
  variants.emplace_back("stroke-dasharray", base);
  variants.back().second.strokeDasharray.set(StrokeDasharray{Lengthd(3, Lengthd::Unit::None)},
                                             Specificity());
  variants.emplace_back("font-family", base);
  variants.back().second.fontFamily.set(SmallVector<RcString, 1>{RcString("monospace")},
                                        Specificity());
  variants.emplace_back("transform-origin", base);
  variants.back().second.transformOrigin.set(
      TransformOrigin{Lengthd(1, Lengthd::Unit::Px), Lengthd(3, Lengthd::Unit::Px)}, Specificity());
  PropertyRegistry unparsed;
  unparsed.parseStyle(
      "fill: red; stroke-dasharray: 1 2; font-family: serif; transform-origin: 1px 2px; "
      "transform: translate(2px)");
  variants.emplace_back("unparsed declaration", std::move(unparsed));

  for (const auto& [label, variant] : variants) {
    SCOPED_TRACE(label);
    EXPECT_THAT(variant, Ne(base));
  }
}

TEST(PropertyRegistry, ComplexPropertyBytesChargesRetainedVectorCapacity) {
  PropertyRegistry dashRegistry;
  StrokeDasharray dasharray;
  dasharray.reserve(8);
  dasharray.emplace_back(1.0, Lengthd::Unit::Px);
  const std::size_t dashCapacity = dasharray.capacity();
  dashRegistry.strokeDasharray.set(std::move(dasharray), Specificity());
  EXPECT_EQ(dashRegistry.complexPropertyBytes(), dashCapacity * sizeof(Lengthd));

  PropertyRegistry familyRegistry;
  SmallVector<RcString, 1> families;
  families.emplace_back(RcString("Alpha"));
  families.emplace_back(RcString("Beta"));
  families.emplace_back(RcString("Gamma"));
  families.emplace_back(RcString("Delta"));
  families.resize(1);
  const std::size_t familyCapacity = families.capacity();
  const std::size_t retainedFamilyStringBytes = families.front().size();
  familyRegistry.fontFamily.set(std::move(families), Specificity());
  EXPECT_EQ(familyRegistry.complexPropertyBytes(),
            familyCapacity * sizeof(RcString) + retainedFamilyStringBytes);

  PropertyRegistry filterRegistry;
  std::vector<FilterEffect> effects;
  effects.reserve(8);
  effects.emplace_back(FilterEffect::None{});
  const std::size_t filterCapacity = effects.capacity();
  filterRegistry.filter.set(std::move(effects), Specificity());
  EXPECT_EQ(filterRegistry.complexPropertyBytes(), filterCapacity * sizeof(FilterEffect));

  css::Function function(RcString("translate"), FileOffset::Offset(0));
  function.values.reserve(8);
  function.values.emplace_back(Token(Token::Ident("value"), 0));
  const std::size_t nestedCapacity = function.values.capacity();
  std::vector<ComponentValue> topLevelValues;
  topLevelValues.reserve(8);
  topLevelValues.emplace_back(std::move(function));
  const std::size_t topLevelCapacity = topLevelValues.capacity();
  css::Declaration declaration("transform", std::move(topLevelValues));

  PropertyRegistry unparsedRegistry;
  unparsedRegistry.unparsedProperties.emplace(
      RcString("transform"), parser::UnparsedProperty{std::move(declaration), Specificity()});
  EXPECT_GE(unparsedRegistry.complexPropertyBytes(),
            (topLevelCapacity + nestedCapacity) * sizeof(ComponentValue));
}

TEST(PropertyRegistry, ParseDeclarationError) {
  std::optional<ParseDiagnostic> parseProperty(const css::Declaration& declaration);

  css::Declaration declaration("color", {ComponentValue(Token(Token::Ident("invalid-color"), 0))});

  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
              ParseErrorIs("Invalid color 'invalid-color'"));
}

TEST(PropertyRegistry, ParseDeclarationHash) {
  css::Declaration declaration(
      "color", {ComponentValue(Token(Token::Hash(Token::Hash::Type::Id, "FFF"), 0))});

  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()), Eq(std::nullopt));
  EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0xFF, 0xFF, 0xFF))));
}

TEST(PropertyRegistry, UnsupportedProperty) {
  css::Declaration declaration("not-supported", {ComponentValue(Token(Token::Ident("test"), 0))});

  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
              Optional(ParseErrorIs("Unknown property 'not-supported'")));
}

TEST(PropertyRegistry, EmptyPropertyNameIsUnknown) {
  css::Declaration declaration("", {ComponentValue(Token(Token::Ident("test"), 0))});

  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
              Optional(ParseErrorIs("Unknown property ''")));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName(""));
  EXPECT_THAT(registry.parsePresentationAttribute("", "test"), ParseResultIs(false));
}

TEST(PropertyRegistry, ParseErrorsAreIgnored) {
  {
    PropertyRegistry registry;
    registry.parseStyle("color: red");
    EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))));

    // If an invalid value is set, the previous value is retained and the new property is ignored.
    registry.parseStyle("color: invalid");
    EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))))
        << "Invalid property should be ignored";
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("color: invalid");
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))))
        << "Invalid property should be ignored";
  }
}

TEST(PropertyRegistry, BuiltinKeywords) {
  {
    PropertyRegistry registry;
    registry.parseStyle("color: initial");
    EXPECT_EQ(registry.color.state, PropertyState::ExplicitInitial);
    EXPECT_TRUE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));

    registry.parseStyle("color: inherit");
    EXPECT_EQ(registry.color.state, PropertyState::Inherit);
    EXPECT_TRUE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));

    registry.parseStyle("color: unset");
    EXPECT_EQ(registry.color.state, PropertyState::ExplicitUnset);
    EXPECT_TRUE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("color: inherit invalid");
    EXPECT_FALSE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));
  }
}

TEST(PropertyRegistry, ParseColor) {
  PropertyRegistry registry;
  registry.parseStyle("color: red");
  EXPECT_TRUE(registry.color.isSpecified());
  EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))));
}

TEST(PropertyRegistry, RejectsCommaSeparatedTextDecoration) {
  PropertyRegistry registry;

  EXPECT_THAT(
      registry.parsePresentationAttribute("text-decoration", "underline,overline,line-through"),
      ParseErrorIs("Invalid text-decoration value"));
  EXPECT_EQ(registry.textDecoration.get(), TextDecoration::None);
}

TEST(PropertyRegistry, ParsePresentationAttribute) {
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("color", "red"), ParseResultIs(true));
    EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("not_supported", "red"), ParseResultIs(false));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("color", ""), ParseErrorIs("No color found"));
    EXPECT_FALSE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("color", "invalid"),
                ParseErrorIs("Invalid color 'invalid'"));
    EXPECT_FALSE(registry.color.isSpecified());
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("color", "red !important"),
                ParseErrorIs("Expected a single color"));
    EXPECT_FALSE(registry.color.isSpecified()) << "!important is not supported";
    EXPECT_THAT(registry.color.get(), Eq(Color(RGBA(0, 0, 0, 0xFF))));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("color", " /*comment*/ red "),
                ParseResultIs(true));
    EXPECT_TRUE(registry.color.isSpecified()) << "Comments and whitespace should be ignored";
    EXPECT_THAT(registry.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))));
  }
}

TEST(PropertyRegistry, MaskTypeGrammarAndCascade) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.maskType.get(), Optional(MaskType::Luminance));

  registry.parseStyle("mask-type: alpha");
  EXPECT_THAT(registry.maskType.get(), Optional(MaskType::Alpha));

  PropertyRegistry attributeRegistry;
  EXPECT_THAT(attributeRegistry.parsePresentationAttribute("mask-type", "alpha"),
              ParseResultIs(true));
  EXPECT_THAT(attributeRegistry.maskType.get(), Optional(MaskType::Alpha));

  PropertyRegistry invalidRegistry;
  css::Declaration invalid = css::CSS::ParseStyleAttribute("mask-type: invalid").at(0);
  EXPECT_THAT(invalidRegistry.parseProperty(invalid, Specificity()),
              ParseErrorIs("Invalid mask-type value"));
  EXPECT_THAT(invalidRegistry.maskType.get(), Optional(MaskType::Luminance));

  PropertyRegistry parent;
  parent.parseStyle("mask-type: alpha");
  const PropertyRegistry child = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(child.maskType.get(), Optional(MaskType::Luminance));
}

TEST(PropertyRegistry, ColorInterpolationMetadataSupportsInheritance) {
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("color-interpolation")));
  EXPECT_THAT(PropertyRegistry::isPresentationAttributeInherited("color-interpolation"),
              testing::IsTrue());
}

TEST(PropertyRegistry, ColorInterpolationGrammar) {
  for (std::string_view value : {"sRGB", "linearRGB", "auto", "inherit", "initial", "unset"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("color-interpolation: ") + std::string(value))
            .at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()), Eq(std::nullopt));
  }
}

TEST(PropertyRegistry, ColorInterpolationCascadeAndDefaults) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.colorInterpolation.get(), Optional(ColorInterpolation::SRGB));
  registry.parseStyle("color-interpolation: linearRGB");
  EXPECT_THAT(registry.colorInterpolation.get(), Optional(ColorInterpolation::LinearRGB));
  const PropertyRegistry child = PropertyRegistry().inheritFrom(registry);
  EXPECT_THAT(child.colorInterpolation.get(), Optional(ColorInterpolation::LinearRGB));
  registry.parseStyle("color-interpolation: auto");
  EXPECT_THAT(registry.colorInterpolation.get(), Optional(ColorInterpolation::Auto));
  PropertyRegistry invalidRegistry;
  const css::Declaration invalid =
      css::CSS::ParseStyleAttribute("color-interpolation: invalid").at(0);
  EXPECT_THAT(invalidRegistry.parseProperty(invalid, Specificity()),
              ParseErrorIs("Invalid color-interpolation value"));
  EXPECT_THAT(invalidRegistry.colorInterpolation.get(), Optional(ColorInterpolation::SRGB));
}

TEST(PropertyRegistry, Fill) {
  // Initial value of fill is black.
  const PaintServer kInitialFill(PaintServer::Solid(Color(RGBA(0, 0, 0, 0xFF))));

  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));

    registry.parseStyle("fill: none");
    EXPECT_TRUE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::None())));

    registry.parseStyle("fill: red  ");
    EXPECT_THAT(registry.fill.get(),
                Optional(PaintServer(PaintServer::Solid(Color(RGBA(0xFF, 0, 0, 0xFF))))));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("fill", ""),
                ParseErrorIs("Invalid paint server value"));
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: red asdf");
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));

    registry.parseStyle("fill: asdf");
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: context-fill");
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ContextFill())));
    registry.parseStyle("fill: \t context-stroke");
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ContextStroke())));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: context-stroke invalid");
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: url(#test)");
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ElementReference("#test"))));

    registry.parseStyle("fill: url(#test) none");
    EXPECT_THAT(registry.fill.get(),
                Optional(PaintServer(PaintServer::ElementReference::WithNoneFallback("#test"))));

    registry.parseStyle("fill: url(#test) green");
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ElementReference(
                                         "#test", Color(RGBA(0, 128, 0, 0xFF))))));

    registry.parseStyle("fill: url(#test)   lime\t  ");
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ElementReference(
                                         "#test", Color(RGBA(0, 0xFF, 0, 0xFF))))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: url(#test) invalid");
    EXPECT_FALSE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(kInitialFill));
  }
}

TEST(PropertyRegistry, PaintUrlsResolveDecodedReferences) {
  struct Case {
    std::string_view value;
    std::string_view reference;
  };
  const Case cases[] = {
      {"url(#paint)", "#paint"},
      {R"(url('#paint'))", "#paint"},
      {R"(URL( "#paint" ))", "#paint"},
      {R"(url("#paint\"quoted"))", "#paint\"quoted"},
      {R"(url('#paint\'quoted'))", "#paint'quoted"},
      {R"(url("#pa\69 nt"))", "#paint"},
  };
  for (std::string_view property : {"fill", "stroke"}) {
    for (const Case& test : cases) {
      for (bool presentationAttribute : {false, true}) {
        SCOPED_TRACE(testing::Message() << property << ": " << test.value
                                        << " presentation=" << presentationAttribute);
        PropertyRegistry registry;
        if (presentationAttribute) {
          EXPECT_THAT(registry.parsePresentationAttribute(property, test.value),
                      ParseResultIs(true));
        } else {
          const css::Declaration declaration =
              css::CSS::ParseStyleAttribute(std::string(property) + ": " + std::string(test.value))
                  .at(0);
          EXPECT_THAT(registry.parseProperty(declaration, Specificity()), Eq(std::nullopt));
        }
        const auto& paint = property == "fill" ? registry.fill : registry.stroke;
        EXPECT_THAT(paint.get(), Optional(PaintServer(PaintServer::ElementReference(
                                     Reference(RcString(test.reference))))));
      }
    }
  }
}

TEST(PropertyRegistry, PaintUrlsSupportFallbacks) {
  for (std::string_view url : {"url(#paint)", "url('#paint')", "url(\"#paint\")"}) {
    for (std::string_view fallback : {"none", "red"}) {
      for (std::string_view property : {"fill", "stroke"}) {
        const std::string value = std::string(url) + "  " + std::string(fallback) + " \t";
        SCOPED_TRACE(testing::Message() << property << ": " << value);
        PropertyRegistry registry;
        EXPECT_THAT(registry.parsePresentationAttribute(property, value), ParseResultIs(true));
        const auto& paint = property == "fill" ? registry.fill : registry.stroke;
        EXPECT_THAT(
            paint.get(),
            Optional(PaintServer(
                fallback == "none"
                    ? PaintServer::ElementReference::WithNoneFallback("#paint")
                    : PaintServer::ElementReference("#paint", Color(RGBA(255, 0, 0, 255))))));
      }
    }
  }
}

/// The fallback `none` paints like a missing fallback, but it is a part of the computed value.
TEST(PropertyRegistry, PaintKeepsTheFallbackNone) {
  for (const std::string_view value : {"url(#a) none", "url(#a) NONE", "url('#a') none"}) {
    for (const bool attribute : {false, true}) {
      SCOPED_TRACE(testing::Message() << value << (attribute ? " as attribute" : " in style"));
      PropertyRegistry registry;
      if (attribute) {
        EXPECT_THAT(registry.parsePresentationAttribute("fill", value), ParseResultIs(true));
      } else {
        registry.parseStyle("fill: " + std::string(value));
      }
      EXPECT_THAT(registry.fill.get(), Optional(ToStringIs("PaintServer(url(#a) none)")));
    }
  }
}

TEST(PropertyRegistry, PaintUrlsRejectMalformedArgumentsAndTrailingTokens) {
  for (std::string_view value :
       {R"(url("#paint" extra))", R"(url("#paint" "#other"))", R"(url("#paint",))",
        R"(url('#paint') none red)", R"(url(#paint) none red)", R"(url('#paint') red none)",
        R"(url('#paint') bogus)"}) {
    for (std::string_view property : {"fill", "stroke"}) {
      SCOPED_TRACE(testing::Message() << property << ": " << value);
      PropertyRegistry registry;
      EXPECT_THAT(registry.parsePresentationAttribute(property, value),
                  ParseErrorIs(testing::StartsWith("Invalid paint server")));
      const auto& paint = property == "fill" ? registry.fill : registry.stroke;
      EXPECT_THAT(paint.isSpecified(), testing::IsFalse());
    }
  }
}

TEST(PropertyRegistry, CommonPaintPresentationAttributesAvoidComponentTokenization) {
  struct ValidFastCase {
    std::string_view value;
    PaintServer expected;
  };
  const ValidFastCase cases[] = {
      {"url(#g)", PaintServer(PaintServer::ElementReference("#g"))},
      {" \t\n\r\fURL( #g )\t ", PaintServer(PaintServer::ElementReference("#g"))},
      {"none", PaintServer(PaintServer::None())},
      {"NONE", PaintServer(PaintServer::None())},
      {"context-fill", PaintServer(PaintServer::ContextFill())},
      {"Context-Stroke", PaintServer(PaintServer::ContextStroke())},
      {"red", PaintServer(PaintServer::Solid(Color(RGBA(0xFF, 0, 0, 0xFF))))},
      {"currentColor", PaintServer(PaintServer::Solid(Color(Color::CurrentColor())))},
      {"transparent", PaintServer(PaintServer::Solid(Color(RGBA(0, 0, 0, 0))))},
      {"#123", PaintServer(PaintServer::Solid(Color(RGBA(0x11, 0x22, 0x33, 0xFF))))},
      {"#1234", PaintServer(PaintServer::Solid(Color(RGBA(0x11, 0x22, 0x33, 0x44))))},
      {"#112233", PaintServer(PaintServer::Solid(Color(RGBA(0x11, 0x22, 0x33, 0xFF))))},
      {"#11223380", PaintServer(PaintServer::Solid(Color(RGBA(0x11, 0x22, 0x33, 0x80))))},
      {"url(#g) none", PaintServer(PaintServer::ElementReference::WithNoneFallback("#g"))},
      {"url(#g) red",
       PaintServer(PaintServer::ElementReference("#g", Color(RGBA(0xFF, 0, 0, 0xFF))))},
      {"url(#g) currentColor",
       PaintServer(PaintServer::ElementReference("#g", Color(Color::CurrentColor())))},
      {"url(#g) #00ff00",
       PaintServer(PaintServer::ElementReference("#g", Color(RGBA(0, 0xFF, 0, 0xFF))))},
  };

  for (std::string_view property : {"fill", "stroke"}) {
    for (const ValidFastCase& test : cases) {
      SCOPED_TRACE(testing::Message() << property << ": " << test.value);
      PropertyRegistry registry;
      const std::uint64_t tokenizationsBefore =
          parser::PropertyParseFnParams::componentValueTokenizationsForTesting();
      EXPECT_THAT(registry.parsePresentationAttribute(property, test.value), ParseResultIs(true));
      EXPECT_THAT(parser::PropertyParseFnParams::componentValueTokenizationsForTesting() -
                      tokenizationsBefore,
                  Eq(0u));
      const auto& paint = property == "fill" ? registry.fill : registry.stroke;
      EXPECT_THAT(paint.get(), Optional(Eq(test.expected)));
    }
  }
}

TEST(PropertyRegistry, ComplexAndInvalidPaintPresentationAttributesFallBackToTokenizer) {
  struct ValidFallbackCase {
    std::string_view value;
    PaintServer expected;
  };
  const ValidFallbackCase validCases[] = {
      {R"(u\72l(#g))", PaintServer(PaintServer::ElementReference("#g"))},
      {R"(url(#\67))", PaintServer(PaintServer::ElementReference("#g"))},
      {"url(#g)/*c*/", PaintServer(PaintServer::ElementReference("#g"))},
      {R"(url("#g"))", PaintServer(PaintServer::ElementReference("#g"))},
      {"rgb(1, 2, 3)", PaintServer(PaintServer::Solid(Color(RGBA(1, 2, 3, 0xFF))))},
      {"url(#g) rgb(1, 2, 3)",
       PaintServer(PaintServer::ElementReference("#g", Color(RGBA(1, 2, 3, 0xFF))))},
  };

  for (std::string_view property : {"fill", "stroke"}) {
    for (const ValidFallbackCase& test : validCases) {
      SCOPED_TRACE(testing::Message() << property << ": " << test.value);
      PropertyRegistry registry;
      const std::uint64_t tokenizationsBefore =
          parser::PropertyParseFnParams::componentValueTokenizationsForTesting();
      EXPECT_THAT(registry.parsePresentationAttribute(property, test.value), ParseResultIs(true));
      EXPECT_THAT(parser::PropertyParseFnParams::componentValueTokenizationsForTesting() -
                      tokenizationsBefore,
                  Eq(1u));
      const auto& paint = property == "fill" ? registry.fill : registry.stroke;
      EXPECT_THAT(paint.get(), Optional(Eq(test.expected)));
    }
  }

  struct InvalidFallbackCase {
    std::string_view value;
    std::string_view reason;
    std::size_t offset;
  };
  const InvalidFallbackCase invalidCases[] = {
      {"url(#", "Invalid paint server url, failed to parse fallback", 5u},
      {"  url(#g) bogus", "Invalid paint server url, failed to parse fallback", 10u},
      {"  none extra", "Unexpected tokens after paint server value", 6u},
      {"  url(#a #b)", "Invalid paint server", 2u},
      {"  bogus", "Invalid paint server", 2u},
  };

  for (std::string_view property : {"fill", "stroke"}) {
    for (const InvalidFallbackCase& test : invalidCases) {
      SCOPED_TRACE(testing::Message() << property << ": " << test.value);
      PropertyRegistry registry;
      const std::uint64_t tokenizationsBefore =
          parser::PropertyParseFnParams::componentValueTokenizationsForTesting();
      EXPECT_THAT(registry.parsePresentationAttribute(property, test.value),
                  testing::AllOf(ParseErrorIs(test.reason), ParseErrorPos(0, test.offset)));
      EXPECT_THAT(parser::PropertyParseFnParams::componentValueTokenizationsForTesting() -
                      tokenizationsBefore,
                  Eq(1u));
      const auto& paint = property == "fill" ? registry.fill : registry.stroke;
      EXPECT_THAT(paint.isSpecified(), testing::IsFalse());
    }
  }
}

TEST(PropertyRegistry, Stroke) {
  // Initial value of stroke is none.
  const PaintServer kInitialFill(PaintServer::None{});

  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.stroke.isSpecified());
    EXPECT_THAT(registry.stroke.get(), Optional(kInitialFill));

    registry.parseStyle("stroke: none");
    EXPECT_TRUE(registry.stroke.isSpecified());
    EXPECT_THAT(registry.stroke.get(), Optional(PaintServer(PaintServer::None())));

    registry.parseStyle("stroke: red  ");
    EXPECT_THAT(registry.stroke.get(),
                Optional(PaintServer(PaintServer::Solid(Color(RGBA(0xFF, 0, 0, 0xFF))))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke: red asdf");
    EXPECT_FALSE(registry.stroke.isSpecified());
    EXPECT_THAT(registry.stroke.get(), Optional(kInitialFill));

    registry.parseStyle("stroke: asdf");
    EXPECT_FALSE(registry.stroke.isSpecified());
    EXPECT_THAT(registry.stroke.get(), Optional(kInitialFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke: context-stroke");
    EXPECT_THAT(registry.stroke.get(), Optional(PaintServer(PaintServer::ContextStroke())));
    registry.parseStyle("stroke: \t context-stroke");
    EXPECT_THAT(registry.stroke.get(), Optional(PaintServer(PaintServer::ContextStroke())));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke: context-stroke invalid");
    EXPECT_FALSE(registry.stroke.isSpecified());
    EXPECT_THAT(registry.stroke.get(), Optional(kInitialFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke: url(#test)");
    EXPECT_THAT(registry.stroke.get(),
                Optional(PaintServer(PaintServer::ElementReference("#test"))));

    registry.parseStyle("stroke: url(#test) none");
    EXPECT_THAT(registry.stroke.get(),
                Optional(PaintServer(PaintServer::ElementReference::WithNoneFallback("#test"))));

    registry.parseStyle("stroke: url(#test) green");
    EXPECT_THAT(registry.stroke.get(), Optional(PaintServer(PaintServer::ElementReference(
                                           "#test", Color(RGBA(0, 128, 0, 0xFF))))));

    registry.parseStyle("stroke: url(#test)   lime\t  ");
    EXPECT_THAT(registry.stroke.get(), Optional(PaintServer(PaintServer::ElementReference(
                                           "#test", Color(RGBA(0, 0xFF, 0, 0xFF))))));
  }
}

TEST(PropertyRegistry, FontStyle) {
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.fontStyle.isSpecified());
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Normal));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-style: normal");
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Normal));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-style: italic");
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-style: oblique");
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Oblique));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-style: invalid");
    EXPECT_FALSE(registry.fontStyle.isSpecified());
  }

  // Presentation attribute.
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("font-style", "italic"), ParseResultIs(true));
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
  }
}

TEST(PropertyRegistry, FontStyleObliqueAngle) {
  for (const auto& [value, expected] : std::initializer_list<std::pair<const char*, const char*>>{
           {"oblique", "oblique"},
           {"oblique 14deg", "oblique"},
           {"oblique 20deg", "oblique 20deg"},
           {"OBLIQUE -7.5DEG", "oblique -7.5deg"},
           {"oblique 90deg", "oblique 90deg"},
           {"oblique -90deg", "oblique -90deg"},
           {"oblique 10grad", "oblique 9deg"},
           {"oblique 1rad", "oblique 57.29577951308232deg"},
           {"oblique 0.125turn", "oblique 45deg"},
           {"oblique calc(30deg * 2)", "oblique 60deg"},
           // The range limits the result of a math function, but makes a literal invalid.
           {"oblique calc(100deg)", "oblique 90deg"},
           {"oblique calc(-100deg)", "oblique -90deg"},
           {"oblique 0deg", "normal"},
           {"oblique calc(10deg - 10deg)", "normal"},
       }) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("font-style: italic");
    registry.parseStyle(std::string("font-style: ") + value);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs(expected)));

    PropertyRegistry attribute;
    EXPECT_THAT(attribute.parsePresentationAttribute("font-style", value), ParseResultIs(true));
    EXPECT_THAT(attribute.fontStyle.get(), Optional(ToStringIs(expected)));
  }
}

TEST(PropertyRegistry, FontStyleRejectsInvalidObliqueAngles) {
  for (const char* value :
       {"oblique 91deg", "oblique -91deg", "oblique 1turn", "oblique 1e300deg", "oblique 0",
        "oblique 10", "oblique 10px", "oblique 10deg 20deg", "oblique calc(1px)", "oblique foo",
        "10deg", "10deg oblique", "italic 10deg", "normal 0deg"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("font-style: italic");
    registry.parseStyle(std::string("font-style: ") + value);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs("italic")));
  }
}

TEST(PropertyRegistry, FontStyleObliqueAngleCascades) {
  PropertyRegistry parent;
  parent.parseStyle("font-style: oblique -15deg");
  for (const char* style : {"", "font-style: inherit", "font-style: unset"}) {
    SCOPED_TRACE(style);
    PropertyRegistry child;
    child.parseStyle(style);
    EXPECT_THAT(child.inheritFrom(parent).fontStyle.get(), Optional(ToStringIs("oblique -15deg")));
  }

  PropertyRegistry important;
  important.parseStyle("font-style: oblique 20deg !important; font-style: italic");
  EXPECT_THAT(important.fontStyle.get(), Optional(ToStringIs("oblique 20deg")));

  PropertyRegistry attribute;
  EXPECT_THAT(attribute.parsePresentationAttribute("font-style", "oblique 12deg"),
              ParseResultIs(true));
  EXPECT_EQ(attribute.clearPresentationAttribute("font-style"),
            PropertyRegistry::PresentationAttributeClear::Cleared);
  EXPECT_THAT(attribute.fontStyle.get(), Optional(ToStringIs("normal")));
}

// Elements with equal declaration keys share one computed style.
TEST(PropertyRegistry, FontStyleObliqueAngleIsPartOfTheDeclarationKey) {
  const auto parse = [](std::string_view value) {
    PropertyRegistry registry;
    registry.parseStyle("font-style: " + std::string(value));
    return registry;
  };
  const PropertyRegistry first = parse("oblique 10deg");
  const PropertyRegistry second = parse("oblique 30deg");
  ASSERT_THAT(first.fontStyle.get(), Optional(ToStringIs("oblique 10deg")));
  ASSERT_THAT(first.localDeclarationKey(), Optional(testing::_));
  EXPECT_THAT(parse("oblique 10deg").localDeclarationKey(), Eq(first.localDeclarationKey()));
  EXPECT_THAT(second.localDeclarationKey(), Ne(first.localDeclarationKey()));
  EXPECT_THAT(first, Eq(parse("oblique 10deg")));
  EXPECT_THAT(first, Ne(second));
}

TEST(PropertyRegistry, LocalDeclarationKeyIncludesTheSystemColor) {
  const auto parse = [](std::string_view style) {
    PropertyRegistry registry;
    registry.parseStyle(style);
    return registry;
  };
  const PropertyRegistry keyword = parse("fill: canvastext");
  const PropertyRegistry plain = parse("fill: black");
  ASSERT_THAT(keyword.localDeclarationKey(), Optional(testing::_));
  EXPECT_THAT(parse("fill: CanvasText").localDeclarationKey(), Eq(keyword.localDeclarationKey()));
  EXPECT_THAT(plain.localDeclarationKey(), Ne(keyword.localDeclarationKey()));
  EXPECT_THAT(plain, Ne(keyword));
}

TEST(PropertyRegistry, FontVariationSettingsParseCascadeAndCanonicalize) {
  constexpr uint32_t kGrad = 0x47524144u;
  constexpr uint32_t kWeight = 0x77676874u;
  constexpr uint32_t kWidth = 0x77647468u;

  PropertyRegistry parent;
  EXPECT_THAT(parent.fontVariationSettings.get()->empty(), testing::IsTrue());
  parent.parseStyle(
      "font-variation-settings: 'wght' 300, 'wdth' calc(50 + 25), 'wght' 700, 'GRAD' -200");
  ASSERT_THAT(parent.fontVariationSettings.isSpecified(), testing::IsTrue());
  const FontVariationSettings parsed = *parent.fontVariationSettings.get();
  ASSERT_THAT(parsed.size(), testing::Eq(3u));
  EXPECT_THAT(parsed.value(kGrad), Optional(-200.0));
  EXPECT_THAT(parsed.value(kWeight), Optional(700.0));
  EXPECT_THAT(parsed.value(kWidth), Optional(75.0));

  const PropertyRegistry child = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(child.fontVariationSettings.get(), Optional(parsed));

  parent.parseStyle("font-variation-settings: normal");
  EXPECT_THAT(parent.fontVariationSettings.get()->empty(), testing::IsTrue());
}

TEST(PropertyRegistry, FontVariationSettingsAllowNoWhitespaceAfterTheTag) {
  PropertyRegistry registry;
  registry.parseStyle("font-variation-settings: \"wght\"700,'slnt'-10");
  ASSERT_THAT(registry.fontVariationSettings.isSpecified(), testing::IsTrue());
  EXPECT_THAT(registry.fontVariationSettings.get()->value(0x77676874u), Optional(700.0));
  EXPECT_THAT(registry.fontVariationSettings.get()->value(0x736c6e74u), Optional(-10.0));
}

TEST(PropertyRegistry, FontVariationSettingsCensorNonFiniteMath) {
  PropertyRegistry registry;
  registry.parseStyle(
      "font-variation-settings: 'wght' calc(infinity), 'wdth' calc(-infinity), 'slnt' calc(NaN)");
  ASSERT_THAT(registry.fontVariationSettings.isSpecified(), testing::IsTrue());
  const FontVariationSettings settings = *registry.fontVariationSettings.get();
  constexpr double kLargest = std::numeric_limits<float>::max();
  EXPECT_THAT(settings.value(0x77676874u), Optional(kLargest));
  EXPECT_THAT(settings.value(0x77647468u), Optional(-kLargest));
  EXPECT_THAT(settings.value(0x736c6e74u), Optional(0.0));
}

TEST(PropertyRegistry, FontVariationSettingsRejectMalformedOrExcessiveLists) {
  for (const std::string_view value :
       {"'abc' 1", "'abcde' 1", "'wght'", "'wght' nope", "'wght' 1 'wdth' 2", "'wght' 1,"}) {
    PropertyRegistry registry;
    registry.parseStyle("font-variation-settings: " + std::string(value));
    EXPECT_THAT(registry.fontVariationSettings.isSpecified(), testing::IsFalse()) << value;
  }

  std::string excessive = "font-variation-settings:";
  for (std::size_t index = 0; index <= FontVariationSettings::kMaximumExplicitAxes; ++index) {
    const char suffix = static_cast<char>('A' + index);
    excessive += index == 0 ? " 'AAA" : ", 'AAA";
    excessive.push_back(suffix);
    excessive += "' 1";
  }
  PropertyRegistry registry;
  registry.parseStyle(excessive);
  EXPECT_THAT(registry.fontVariationSettings.isSpecified(), testing::IsFalse());
}

TEST(PropertyRegistry, FontOpticalSizingParsesAndInherits) {
  PropertyRegistry parent;
  EXPECT_THAT(parent.fontOpticalSizing.get(), Optional(true));
  parent.parseStyle("font-optical-sizing: none");
  EXPECT_THAT(parent.fontOpticalSizing.get(), Optional(false));

  const PropertyRegistry child = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(child.fontOpticalSizing.get(), Optional(false));

  parent.parseStyle("font-optical-sizing: auto none");
  EXPECT_THAT(parent.fontOpticalSizing.get(), Optional(false));
  parent.parseStyle("font-optical-sizing: 12");
  EXPECT_THAT(parent.fontOpticalSizing.get(), Optional(false));
  parent.parseStyle("font-optical-sizing: AuTo");
  EXPECT_THAT(parent.fontOpticalSizing.get(), Optional(true));
}

TEST(PropertyRegistry, FontShorthandResetsOmittedLonghands) {
  PropertyRegistry registry;
  registry.parseStyle(
      "font-style: italic; font-weight: bold; font-stretch: condensed; font-variant: small-caps; "
      "font-size: 18px; font-family: inherited; font-kerning: none; "
      "font-variation-settings: 'wght' 812; font-optical-sizing: none");

  registry.parseStyle("font: 50px 'Noto Sans'");

  EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Normal));
  EXPECT_THAT(registry.fontWeight.get(), Optional(400));
  EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Normal)));
  EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::Normal));
  EXPECT_THAT(registry.fontKerning.get(), Optional(FontKerning::Auto));
  EXPECT_THAT(registry.fontOpticalSizing.get(), Optional(true));
  EXPECT_THAT(registry.fontVariationSettings.get()->empty(), testing::IsTrue());
  EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(50, Lengthd::Unit::Px)));
  EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("Noto Sans"))));
}

TEST(PropertyRegistry, FontKerningAndSizeAdjustInherit) {
  PropertyRegistry parent;
  parent.parseStyle("font-kerning: none; font-size-adjust: 0.3");

  const PropertyRegistry inherited = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(inherited.fontKerning.get(), Optional(FontKerning::None));
  ASSERT_TRUE(inherited.fontSizeAdjust.get().has_value());
  ASSERT_TRUE(inherited.fontSizeAdjust.get()->has_value());
  EXPECT_DOUBLE_EQ(**inherited.fontSizeAdjust.get(), 0.3);

  PropertyRegistry reset;
  reset.parseStyle("font-kerning: normal; font-size-adjust: none");
  EXPECT_THAT(reset.fontKerning.get(), Optional(FontKerning::Normal));
  ASSERT_TRUE(reset.fontSizeAdjust.get().has_value());
  EXPECT_FALSE(reset.fontSizeAdjust.get()->has_value());
}

TEST(PropertyRegistry, FontShorthandRejectsConflictsWithoutPartialMutation) {
  PropertyRegistry registry;
  registry.parseStyle(
      "font-style: italic; font-weight: bold; font-size: 18px; font-family: preserved");

  registry.parseStyle("font: italic oblique 50px 'Noto Sans'");

  EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
  EXPECT_THAT(registry.fontWeight.get(), Optional(700));
  EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(18, Lengthd::Unit::Px)));
  EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("preserved"))));

  registry.parseStyle("font: 50px 'Noto Sans',");
  EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("preserved"))));
}

// SVG 2 lists the font longhands as presentation attributes, but not the `font` shorthand.
TEST(PropertyRegistry, FontShorthandIsNotAPresentationAttribute) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.parsePresentationAttribute("font", "50px Noto Sans"), ParseResultIs(false));
  EXPECT_EQ(registry.numPropertiesSet(), 0);
  EXPECT_THAT(PropertyRegistry::isPresentationAttributeName("font"), testing::IsFalse());
}

TEST(PropertyRegistry, FontShorthandAcceptsSizeKeywordsStretchAndLineHeight) {
  PropertyRegistry registry;
  registry.parseStyle("font: italic small-caps bold expanded large/1.2 Noto Sans");

  EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
  EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps));
  EXPECT_THAT(registry.fontWeight.get(), Optional(700));
  EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Expanded)));
  EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(12.0 * 6.0 / 5.0, Lengthd::Unit::Px)));
  EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("Noto Sans"))));
}

TEST(PropertyRegistry, NegativeSpacingAndBaselineShiftRemainValid) {
  PropertyRegistry registry;
  registry.parseStyle("letter-spacing:-2px; word-spacing:-3px; baseline-shift:-4px");
  EXPECT_THAT(registry.letterSpacing.get(), Optional(Lengthd(-2, Lengthd::Unit::Px)));
  EXPECT_THAT(registry.wordSpacing.get(), Optional(Lengthd(-3, Lengthd::Unit::Px)));
  EXPECT_THAT(registry.baselineShift.get(),
              Optional(BaselineShift(Lengthd(-4, Lengthd::Unit::Px))));
}

TEST(PropertyRegistry, NumericFontWeightCanPrecedeEveryOptionalPrefix) {
  for (std::string_view prefix :
       {"700 italic small-caps condensed", "700 condensed small-caps italic",
        "small-caps 700 italic condensed", "condensed italic 700 small-caps"}) {
    SCOPED_TRACE(prefix);
    PropertyRegistry registry;
    registry.parseStyle(std::string("font:") + std::string(prefix) + " 24px serif");
    EXPECT_THAT(registry.fontWeight.get(), Optional(700));
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Condensed)));
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(24, Lengthd::Unit::Px)));
    EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("serif"))));
  }
}

TEST(PropertyRegistry, FontShorthandGrammarIsTransactional) {
  for (std::string_view value : {"normal normal normal normal normal 12px serif",
                                 "bold 600 12px serif",
                                 "condensed expanded 12px serif",
                                 "small-caps small-caps 12px serif",
                                 "italic oblique 12px serif",
                                 "12px",
                                 "12px , serif",
                                 "12px serif,",
                                 "12px serif,,sans-serif",

                                 "12px/ serif",
                                 "12px/-1 serif",
                                 "12px/-2px serif",
                                 "-1px serif",
                                 "12px inherit",
                                 "12px initial",
                                 "12px unset",
                                 "12px serif initial",
                                 "12px/normal/normal serif",
                                 "12px 'A' 'B'",
                                 "italic12px serif"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(
        "font: italic small-caps bold condensed 18px preserved; "
        "font-kerning: none; font-size-adjust: 0.4");
    registry.parseStyle(std::string("font: ") + std::string(value));
    EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps));
    EXPECT_THAT(registry.fontWeight.get(), Optional(700));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Condensed)));
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(18, Lengthd::Unit::Px)));
    EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("preserved"))));
    EXPECT_THAT(registry.fontSizeAdjust.get(), Optional(Optional(0.4)));
  }
}

TEST(PropertyRegistry, FontShorthandReusesLonghandValues) {
  PropertyRegistry registry;
  registry.parseStyle("font: 600 large/normal 'Noto Sans' , serif");
  EXPECT_THAT(registry.fontWeight.get(), Optional(600));
  EXPECT_THAT(registry.fontFamily.get(),
              Optional(testing::ElementsAre(RcString("Noto Sans"), RcString("serif"))));
  registry.parseStyle("font: normal normal normal normal 12px '', serif");
  EXPECT_THAT(registry.fontFamily.get(),
              Optional(testing::ElementsAre(RcString(""), RcString("serif"))));
  registry.parseStyle("font: bolder 12px serif");
  EXPECT_THAT(registry.fontWeight.get(), Optional(PropertyRegistry::kFontWeightBolder));
}

TEST(PropertyRegistry, FontShorthandAcceptsAnObliqueAngle) {
  for (const auto& [value, expected] : std::initializer_list<std::pair<const char*, const char*>>{
           {"oblique 20deg 16px serif", "oblique 20deg"},
           {"bold oblique -15deg 16px serif", "oblique -15deg"},
           {"oblique calc(100deg) bold 16px serif", "oblique 90deg"},
           {"oblique 25deg small-caps 753 condensed 16px serif", "oblique 25deg"},
           {"oblique 16px serif", "oblique"},
       }) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("font: ") + value);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs(expected)));
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(16, Lengthd::Unit::Px)));
  }

  for (const char* value : {"oblique 100deg 24px serif", "oblique bold 20deg 24px serif",
                            "20deg oblique 24px serif", "oblique 10deg 20deg 24px serif"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("font: italic 18px serif");
    registry.parseStyle(std::string("font: ") + value);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs("italic")));
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(18, Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, FontShorthandAcceptsSystemFontKeywords) {
  for (const char* keyword :
       {"caption", "icon", "menu", "message-box", "small-caption", "status-bar", "MENU"}) {
    SCOPED_TRACE(keyword);
    PropertyRegistry registry;
    registry.parseStyle(
        "font: italic small-caps bold condensed 24px/32px serif; "
        "font-kerning: none; font-size-adjust: 0.4");
    registry.parseStyle(std::string("font: ") + keyword);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs("normal")));
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::Normal));
    EXPECT_THAT(registry.fontWeight.get(), Optional(400));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Normal)));
    EXPECT_THAT(registry.fontSize.get(), Eq(PropertyRegistry().fontSize.get()));
    EXPECT_THAT(registry.lineHeight.get(), Optional(LineHeight::Normal()));
    EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("sans-serif"))));
    EXPECT_THAT(registry.fontKerning.get(), Optional(FontKerning::Auto));
    EXPECT_THAT(registry.fontSizeAdjust.get(), Optional(std::optional<double>()));
  }
}

// In any other position a system font keyword is a family name.
TEST(PropertyRegistry, FontShorthandSystemFontKeywordsStandAlone) {
  PropertyRegistry registry;
  registry.parseStyle("font: large menu");
  EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("menu"))));

  for (const char* value : {"menu 12px serif", "italic menu", "menu, serif", "'menu'"}) {
    SCOPED_TRACE(value);
    registry.parseStyle("font: italic 18px preserved");
    registry.parseStyle(std::string("font: ") + value);
    EXPECT_THAT(registry.fontStyle.get(), Optional(ToStringIs("italic")));
    EXPECT_THAT(registry.fontFamily.get(), Optional(testing::ElementsAre(RcString("preserved"))));
  }
}

TEST(PropertyRegistry, FontKerningPreservesComputedKeyword) {
  for (std::string_view value : {"auto", "normal", "none"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("font-kerning: ") + std::string(value));
    std::ostringstream output;
    output << *registry.fontKerning.get();
    EXPECT_EQ(output.str(), value);
  }
}

TEST(PropertyRegistry, FontShorthandCssWideKeywordsIncludeResetOnlyLonghands) {
  PropertyRegistry parent;
  parent.parseStyle(
      "font: italic small-caps bold condensed 18px parent; "
      "font-kerning: none; font-size-adjust: 0.4");
  for (std::string_view value : {"inherit", "unset", "initial"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("font: ") + std::string(value));
    const PropertyRegistry inherited = registry.inheritFrom(parent);
    const bool initial = value == "initial";
    EXPECT_THAT(inherited.fontStyle.get(),
                Optional(initial ? FontStyle::Normal : FontStyle::Italic));
    EXPECT_THAT(inherited.fontVariant.get(),
                Optional(initial ? FontVariant::Normal : FontVariant::SmallCaps));
    EXPECT_THAT(inherited.fontWeight.get(), Optional(initial ? 400 : 700));
    EXPECT_THAT(inherited.fontSizeAdjust.get(),
                Optional(initial ? std::optional<double>() : std::optional<double>(0.4)));
  }
  PropertyRegistry registry;
  registry.parseStyle(
      "font-size-adjust: 0.7 !important; font-weight: 900 !important; "
      "font: 12px serif");
  EXPECT_THAT(registry.fontSizeAdjust.get(), Optional(Optional(0.7)));
  EXPECT_THAT(registry.fontWeight.get(), Optional(900));
}

TEST(PropertyRegistry, FontStretch) {
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.fontStretch.isSpecified());
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Normal)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: normal");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Normal)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: ultra-condensed");
    EXPECT_THAT(registry.fontStretch.get(),
                Optional(static_cast<int>(FontStretch::UltraCondensed)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: extra-condensed");
    EXPECT_THAT(registry.fontStretch.get(),
                Optional(static_cast<int>(FontStretch::ExtraCondensed)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: condensed");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Condensed)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: semi-condensed");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::SemiCondensed)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: semi-expanded");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::SemiExpanded)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: expanded");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Expanded)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: extra-expanded");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::ExtraExpanded)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: ultra-expanded");
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::UltraExpanded)));
  }

  // SVG 1.1 relative keywords stored as sentinel values.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: narrower");
    EXPECT_THAT(registry.fontStretch.get(), Optional(PropertyRegistry::kFontStretchNarrower));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: wider");
    EXPECT_THAT(registry.fontStretch.get(), Optional(PropertyRegistry::kFontStretchWider));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: invalid");
    EXPECT_FALSE(registry.fontStretch.isSpecified());
  }

  // Presentation attribute.
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("font-stretch", "condensed"),
                ParseResultIs(true));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Condensed)));
  }
}

TEST(PropertyRegistry, FontVariant) {
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.fontVariant.isSpecified());
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::Normal));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-variant: normal");
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::Normal));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-variant: small-caps");
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-variant: invalid");
    EXPECT_FALSE(registry.fontVariant.isSpecified());
  }

  // Presentation attribute.
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("font-variant", "small-caps"),
                ParseResultIs(true));
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps));
  }
}

TEST(PropertyRegistry, FontSizeAbsoluteKeywords) {
  auto parseFontSize = [](const char* value) {
    PropertyRegistry registry;
    registry.parseStyle(std::string("font-size: ") + value);
    return registry.fontSize.get();
  };

  // Absolute keywords use CSS Fonts Level 4 §2.5.1 scaling factors from medium=12px (UA default).
  // https://www.w3.org/TR/css-fonts-4/#absolute-size-mapping
  EXPECT_TRUE(parseFontSize("medium").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("medium")->value, 12.0);

  EXPECT_TRUE(parseFontSize("large").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("large")->value, 12.0 * 6.0 / 5.0);  // 14.4

  EXPECT_TRUE(parseFontSize("x-large").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("x-large")->value, 18.0);  // 12 * 3/2

  EXPECT_TRUE(parseFontSize("xx-large").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("xx-large")->value, 24.0);  // 12 * 2/1

  EXPECT_TRUE(parseFontSize("small").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("small")->value, 12.0 * 8.0 / 9.0);  // ~10.67

  EXPECT_TRUE(parseFontSize("x-small").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("x-small")->value, 9.0);  // 12 * 3/4

  EXPECT_TRUE(parseFontSize("xx-small").has_value());
  EXPECT_DOUBLE_EQ(parseFontSize("xx-small")->value, 12.0 * 3.0 / 5.0);  // 7.2

  // All absolute keywords are stored as Px units (already resolved).
  EXPECT_EQ(parseFontSize("medium")->unit, Lengthd::Unit::Px);
  EXPECT_EQ(parseFontSize("xx-large")->unit, Lengthd::Unit::Px);
  EXPECT_EQ(parseFontSize("xx-small")->unit, Lengthd::Unit::Px);
}

TEST(PropertyRegistry, FontSizeRelativeKeywordsAndResolution) {
  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: larger");
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(120, Lengthd::Unit::Percent)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: smaller");
    ASSERT_TRUE(registry.fontSize.get().has_value());
    EXPECT_DOUBLE_EQ(registry.fontSize.get()->value, 100.0 / 1.2);
    EXPECT_EQ(registry.fontSize.get()->unit, Lengthd::Unit::Percent);
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 150%");
    registry.resolveFontSize(20.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(30, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 2em");
    registry.resolveFontSize(18.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(36, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 3ex");
    registry.resolveFontSize(10.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(15, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 2rem");
    registry.resolveFontSize(99.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(24, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 1ic");
    registry.resolveFontSize(20.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(20, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-size: 2rex");
    registry.resolveFontSize(30.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(Lengthd(12, Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, FontWeight) {
  {
    PropertyRegistry registry;
    registry.parseStyle("font-weight: normal");
    EXPECT_THAT(registry.fontWeight.get(), Optional(400));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-weight: bold");
    EXPECT_THAT(registry.fontWeight.get(), Optional(700));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-weight: 550");
    EXPECT_THAT(registry.fontWeight.get(), Optional(550));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("font-weight: invalid");
    EXPECT_FALSE(registry.fontWeight.isSpecified());
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("font-weight", "bold"), ParseResultIs(true));
    EXPECT_THAT(registry.fontWeight.get(), Optional(700));
  }
}

TEST(PropertyRegistry, RelativeFontWeightsFollowTheInheritedWeight) {
  struct Case {
    int inherited;
    int bolder;
    int lighter;
  };
  for (const Case& expected : {
           Case{1, 400, 1},
           Case{99, 400, 99},
           Case{100, 400, 100},
           Case{349, 400, 100},
           Case{350, 700, 100},
           Case{549, 700, 100},
           Case{550, 900, 400},
           Case{749, 900, 400},
           Case{750, 900, 700},
           Case{899, 900, 700},
           Case{900, 900, 700},
           Case{950, 950, 700},
           Case{1000, 1000, 700},
       }) {
    SCOPED_TRACE(expected.inherited);
    PropertyRegistry bolder;
    bolder.parseStyle("font-weight: bolder");
    EXPECT_THAT(bolder.fontWeight.get(), Optional(PropertyRegistry::kFontWeightBolder));
    bolder.resolveFontWeight(expected.inherited);
    EXPECT_THAT(bolder.fontWeight.get(), Optional(expected.bolder));

    PropertyRegistry lighter;
    lighter.parseStyle("font-weight: lighter");
    EXPECT_THAT(lighter.fontWeight.get(), Optional(PropertyRegistry::kFontWeightLighter));
    lighter.resolveFontWeight(expected.inherited);
    EXPECT_THAT(lighter.fontWeight.get(), Optional(expected.lighter));
  }
}

TEST(PropertyRegistry, InheritFromNoPaintSkipsPaintServers) {
  PropertyRegistry parent;
  parent.parseStyle("color: red; fill: lime");

  PropertyRegistry child;
  const PropertyRegistry inherited = child.inheritFrom(parent, PropertyInheritOptions::NoPaint);

  EXPECT_THAT(inherited.color.get(), Optional(Color(RGBA(0xFF, 0, 0, 0xFF))));
  EXPECT_FALSE(inherited.fill.isSpecified());
  EXPECT_THAT(inherited.fill.get(),
              Optional(PaintServer(PaintServer::Solid(Color(RGBA(0, 0, 0, 0xFF))))));
}

TEST(PropertyRegistry, IsPresentationAttributeInherited) {
  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeInherited("color"));
  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeInherited("stroke-width"));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeInherited("clip-path"));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeInherited("transform"));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeInherited("not-a-property"));
  // inline-size is a non-inherited SVG2 property.
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeInherited("inline-size"));
  // vector-effect is not inherited per the SVG2 spec.
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeInherited("vector-effect"));
}

TEST(PropertyRegistry, InlineSize) {
  // The initial value is `auto`.
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.inlineSize.isSpecified());
    EXPECT_THAT(registry.inlineSize.get(), Eq(std::nullopt));
  }

  // Recognized as a valid presentation attribute (parsed from both attributes and CSS).
  EXPECT_TRUE(PropertyRegistry::isPresentationAttributeName("inline-size"));

  // A plain length via presentation attribute.
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("inline-size", "200"), ParseResultIs(true));
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthValueIs(200.0, Lengthd::Unit::None)));
  }

  // A length with px units via CSS `style=""`.
  {
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 150px");
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthValueIs(150.0, Lengthd::Unit::Px)));
  }

  // Percentage.
  {
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 50%");
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthValueIs(50.0, Lengthd::Unit::Percent)));
  }

  // `auto` and zero are different values, although neither gives a wrapping area.
  for (const std::string_view value : {"auto", "AUTO", "initial", "unset"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 150px; inline-size: " + std::string(value));
    EXPECT_TRUE(registry.inlineSize.isSpecified());
    EXPECT_THAT(registry.inlineSize.get(), Eq(std::nullopt));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 0");
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthValueIs(0.0, Lengthd::Unit::None)));
  }

  // `inherit` takes the `auto` of the parent.
  {
    PropertyRegistry child;
    child.parseStyle("inline-size: inherit");
    child.inherit(PropertyRegistry());
    EXPECT_THAT(child.inlineSize.get(), Eq(std::nullopt));
  }

  // A negative value is zero in the presentation attribute.
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("inline-size", "-40"), ParseResultIs(true));
    EXPECT_THAT(registry.inlineSize.get()->value, testing::DoubleEq(0.0));
  }
}

/// A CSS declaration of a geometry property.
struct GeometryDeclaration {
  std::string_view name;   ///< Property name.
  std::string_view value;  ///< Property value.
};

void PrintTo(const GeometryDeclaration& item, std::ostream* os) {
  *os << item.name << ": " << item.value;
}

/// The value of the geometry declaration that applies in \p style, as it was written, or "none".
std::string GeometryValueOf(std::string_view style) {
  PropertyRegistry registry;
  registry.parseStyle(style);
  if (registry.unparsedProperties.empty()) {
    return "none";
  }
  return css::SerializeComponentValues(
      registry.unparsedProperties.begin()->second.declaration.values);
}

class InvalidGeometryDeclarationTest : public testing::TestWithParam<GeometryDeclaration> {};

TEST_P(InvalidGeometryDeclarationTest, IsIgnored) {
  const std::string name(GetParam().name);
  const std::string declaration = name + ": " + std::string(GetParam().value);
  EXPECT_THAT(GeometryValueOf(declaration), Eq("none"));
  EXPECT_THAT(GeometryValueOf(name + ": 5px; " + declaration), Eq("5px"));
}

INSTANTIATE_TEST_SUITE_P(
    WithoutUnit, InvalidGeometryDeclarationTest,
    testing::Values(GeometryDeclaration{"cx", "10"}, GeometryDeclaration{"cy", "10"},
                    GeometryDeclaration{"r", "10"}, GeometryDeclaration{"rx", "10"},
                    GeometryDeclaration{"ry", "10"}, GeometryDeclaration{"x", "10"},
                    GeometryDeclaration{"y", "10"}, GeometryDeclaration{"x", "-1.5"},
                    GeometryDeclaration{"cx", "calc(10)"}, GeometryDeclaration{"r", "calc(1 + 2)"},
                    GeometryDeclaration{"width", "calc(10)"},
                    GeometryDeclaration{"width", "calc(2px + 3)"},
                    GeometryDeclaration{"width", "10 20"}));

INSTANTIATE_TEST_SUITE_P(
    Negative, InvalidGeometryDeclarationTest,
    testing::Values(GeometryDeclaration{"r", "-1px"}, GeometryDeclaration{"r", "-10%"},
                    GeometryDeclaration{"rx", "-1px"}, GeometryDeclaration{"rx", "-10%"},
                    GeometryDeclaration{"ry", "-1px"}, GeometryDeclaration{"ry", "-10%"},
                    GeometryDeclaration{"width", "-1px"}, GeometryDeclaration{"width", "-10%"},
                    GeometryDeclaration{"height", "-1px"}, GeometryDeclaration{"height", "-10%"},
                    GeometryDeclaration{"width", "-10"}, GeometryDeclaration{"height", "-1.5"}));

class ValidGeometryDeclarationTest : public testing::TestWithParam<GeometryDeclaration> {};

TEST_P(ValidGeometryDeclarationTest, IsKept) {
  const std::string name(GetParam().name);
  const std::string value(GetParam().value);
  EXPECT_THAT(GeometryValueOf(name + ": 5px; " + name + ": " + value), Eq(value));
}

INSTANTIATE_TEST_SUITE_P(
    Values, ValidGeometryDeclarationTest,
    testing::Values(GeometryDeclaration{"cx", "0"}, GeometryDeclaration{"cx", "-1px"},
                    GeometryDeclaration{"cy", "-4%"}, GeometryDeclaration{"x", "-1px"},
                    GeometryDeclaration{"y", "-4%"}, GeometryDeclaration{"r", "0"},
                    GeometryDeclaration{"r", "4%"}, GeometryDeclaration{"r", "calc(-5px)"},
                    GeometryDeclaration{"r", "calc(2em + 3ex)"}, GeometryDeclaration{"rx", "auto"},
                    GeometryDeclaration{"rx", "0"}, GeometryDeclaration{"ry", "calc(1px - 2px)"},
                    GeometryDeclaration{"width", "auto"}, GeometryDeclaration{"width", "0"},
                    GeometryDeclaration{"height", "calc(-5px)"},
                    GeometryDeclaration{"height", "50%"}));

// In a `style` attribute, a size without a unit is in pixels, as in Chrome and Safari.
TEST(PropertyRegistry, StyleAttributeTakesASizeWithoutAUnit) {
  for (const std::string name : {"width", "height"}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(GeometryValueOf(name + ": 5px; " + name + ": 10"), Eq("10px"));
    EXPECT_THAT(GeometryValueOf(name + ": 1.5 !important; " + name + ": 5px"), Eq("1.5px"));
  }
}

TEST(PropertyRegistry, OtherCssNeedsAUnitForASize) {
  for (const std::string name : {"width", "height"}) {
    SCOPED_TRACE(name);
    const auto declarations = css::CSS::ParseStyleAttribute(name + ": 10");
    ASSERT_THAT(declarations, testing::SizeIs(1));
    PropertyRegistry registry;
    EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity::FromABC(1, 0, 0)),
                Optional(testing::_));
    EXPECT_THAT(registry.unparsedProperties, testing::IsEmpty());
    EXPECT_FALSE(PropertyRegistry::supportsDeclaration(declarations.front()));
    EXPECT_TRUE(PropertyRegistry::supportsStyleAttributeDeclaration(declarations.front()));
  }
}

TEST(PropertyRegistry, InlineSizeRejectsInvalidCssValues) {
  for (const std::string_view value : {"20", "-10px", "-5%", "calc(20)", "none"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 150px; inline-size: " + std::string(value));
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthValueIs(150.0, Lengthd::Unit::Px)));
  }
  for (const std::string_view value : {"0", "calc(-10px)"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("inline-size: 150px; inline-size: " + std::string(value));
    EXPECT_THAT(registry.inlineSize.get(), Optional(LengthIs(testing::DoubleEq(0.0), testing::_)));
  }
}

TEST(PropertyRegistry, VectorEffectParsing) {
  // Initial value is None, and vector-effect is not specified until set.
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.vectorEffect.isSpecified());
    EXPECT_THAT(registry.vectorEffect.get(), Optional(VectorEffect::None));
  }

  const std::pair<const char*, VectorEffect> cases[] = {
      {"none", VectorEffect::None},
      {"non-scaling-stroke", VectorEffect::NonScalingStroke},
      {"non-scaling-size", VectorEffect::NonScalingSize},
      {"non-rotation", VectorEffect::NonRotation},
      {"fixed-position", VectorEffect::FixedPosition},
  };

  // Parsing from a CSS declaration (e.g. `style="..."`).
  for (const auto& [value, expected] : cases) {
    PropertyRegistry registry;
    registry.parseStyle(std::string("vector-effect: ") + value);
    EXPECT_THAT(registry.vectorEffect.get(), Optional(expected)) << "css value: " << value;
    EXPECT_TRUE(registry.vectorEffect.isSpecified()) << "css value: " << value;
  }

  // Parsing from a presentation attribute. Case-insensitive per CSS ident matching.
  for (const auto& [value, expected] : cases) {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("vector-effect", value), ParseResultIs(true))
        << "attr value: " << value;
    EXPECT_THAT(registry.vectorEffect.get(), Optional(expected)) << "attr value: " << value;
  }

  // Invalid values are rejected and leave the property unset (initial value retained).
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("vector-effect", "bogus"),
                ParseErrorIs("Invalid vector-effect"));
    EXPECT_FALSE(registry.vectorEffect.isSpecified());
    EXPECT_THAT(registry.vectorEffect.get(), Optional(VectorEffect::None));
  }
}

TEST(PropertyRegistry, VectorEffectDoesNotInherit) {
  // vector-effect is a non-inherited property: a child does NOT pick up the parent's value
  // unless it explicitly requests `inherit`.
  {
    PropertyRegistry parent;
    parent.parseStyle("vector-effect: non-scaling-stroke");

    PropertyRegistry child;
    const PropertyRegistry inherited = child.inheritFrom(parent);

    EXPECT_FALSE(inherited.vectorEffect.isSpecified());
    EXPECT_THAT(inherited.vectorEffect.get(), Optional(VectorEffect::None));
  }

  // An explicit `inherit` keyword does pull the parent value.
  {
    PropertyRegistry parent;
    parent.parseStyle("vector-effect: non-scaling-stroke");

    PropertyRegistry child;
    child.parseStyle("vector-effect: inherit");
    const PropertyRegistry inherited = child.inheritFrom(parent);

    EXPECT_THAT(inherited.vectorEffect.get(), Optional(VectorEffect::NonScalingStroke));
  }
}

TEST(PropertyRegistry, AdditionalKeywordProperties) {
  {
    const std::pair<const char*, Isolation> cases[] = {
        {"auto", Isolation::Auto},
        {"isolate", Isolation::Isolate},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("isolation: ") + value);
      EXPECT_THAT(registry.isolation.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, DominantBaseline> cases[] = {
        {"auto", DominantBaseline::Auto},
        {"text-bottom", DominantBaseline::TextBottom},
        {"text-after-edge", DominantBaseline::TextBottom},
        {"alphabetic", DominantBaseline::Alphabetic},
        {"ideographic", DominantBaseline::Ideographic},
        {"middle", DominantBaseline::Middle},
        {"central", DominantBaseline::Central},
        {"mathematical", DominantBaseline::Mathematical},
        {"hanging", DominantBaseline::Hanging},
        {"text-top", DominantBaseline::TextTop},
        {"text-before-edge", DominantBaseline::TextTop},
        {"use-script", DominantBaseline::UseScript},
        {"no-change", DominantBaseline::NoChange},
        {"reset-size", DominantBaseline::ResetSize},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("dominant-baseline: ") + value);
      EXPECT_THAT(registry.dominantBaseline.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, DominantBaseline> cases[] = {
        {"auto", DominantBaseline::Auto},
        {"baseline", DominantBaseline::Auto},
        {"before-edge", DominantBaseline::TextTop},
        {"text-before-edge", DominantBaseline::TextTop},
        {"text-top", DominantBaseline::TextTop},
        {"middle", DominantBaseline::Middle},
        {"central", DominantBaseline::Central},
        {"after-edge", DominantBaseline::TextBottom},
        {"text-after-edge", DominantBaseline::TextBottom},
        {"text-bottom", DominantBaseline::TextBottom},
        {"ideographic", DominantBaseline::Ideographic},
        {"alphabetic", DominantBaseline::Alphabetic},
        {"hanging", DominantBaseline::Hanging},
        {"mathematical", DominantBaseline::Mathematical},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("alignment-baseline: ") + value);
      EXPECT_THAT(registry.alignmentBaseline.get(), Optional(expected));
    }

    {
      // `use-script` / `no-change` / `reset-size` are dominant-baseline-only keywords.
      PropertyRegistry registry;
      registry.parseStyle("alignment-baseline: use-script");
      EXPECT_THAT(registry.alignmentBaseline.get(), Optional(DominantBaseline::Auto));
    }
  }

  {
    const std::pair<const char*, MixBlendMode> cases[] = {
        {"normal", MixBlendMode::Normal},
        {"multiply", MixBlendMode::Multiply},
        {"screen", MixBlendMode::Screen},
        {"overlay", MixBlendMode::Overlay},
        {"darken", MixBlendMode::Darken},
        {"lighten", MixBlendMode::Lighten},
        {"color-dodge", MixBlendMode::ColorDodge},
        {"color-burn", MixBlendMode::ColorBurn},
        {"hard-light", MixBlendMode::HardLight},
        {"soft-light", MixBlendMode::SoftLight},
        {"difference", MixBlendMode::Difference},
        {"exclusion", MixBlendMode::Exclusion},
        {"hue", MixBlendMode::Hue},
        {"saturation", MixBlendMode::Saturation},
        {"color", MixBlendMode::Color},
        {"luminosity", MixBlendMode::Luminosity},
        {"plus-lighter", MixBlendMode::PlusLighter},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("mix-blend-mode: ") + value);
      EXPECT_THAT(registry.mixBlendMode.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, WritingMode> cases[] = {
        {"horizontal-tb", WritingMode::HorizontalTb},
        {"vertical-rl", WritingMode::VerticalRl},
        {"vertical-lr", WritingMode::VerticalLr},
        {"lr-tb", WritingMode::HorizontalTb},
        {"lr", WritingMode::HorizontalTb},
        {"rl-tb", WritingMode::HorizontalTb},
        {"rl", WritingMode::HorizontalTb},
        {"tb-rl", WritingMode::VerticalRl},
        {"tb", WritingMode::VerticalRl},
        {"tb-lr", WritingMode::VerticalLr},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("writing-mode: ") + value);
      EXPECT_THAT(registry.writingMode.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, TextOrientation> cases[] = {
        {"mixed", TextOrientation::Mixed},
        {"upright", TextOrientation::Upright},
        {"sideways", TextOrientation::Sideways},
    };
    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("text-orientation: ") + value);
      EXPECT_THAT(registry.textOrientation.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, TextOrientation> cases[] = {
        {"auto", TextOrientation::Mixed},     {"0", TextOrientation::Upright},
        {"0deg", TextOrientation::Upright},   {"90", TextOrientation::Sideways},
        {"90deg", TextOrientation::Sideways},
    };
    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("glyph-orientation-vertical: ") + value);
      EXPECT_THAT(registry.textOrientation.get(), Optional(expected));
    }
  }

  {
    // image-rendering accepts the CSS Images 3 keywords plus the SVG 1.1
    // legacy aliases. CSS keyword matching is case-insensitive, so the
    // camelCase SVG 1.1 spellings AND their minifier-lowercased forms
    // both resolve to the same enum.
    const std::pair<const char*, ImageRendering> cases[] = {
        {"auto", ImageRendering::Auto},
        {"smooth", ImageRendering::Smooth},
        {"crisp-edges", ImageRendering::CrispEdges},
        {"pixelated", ImageRendering::Pixelated},
        {"high-quality", ImageRendering::HighQuality},
        {"optimizeSpeed", ImageRendering::OptimizeSpeed},
        {"optimizespeed", ImageRendering::OptimizeSpeed},
        {"OPTIMIZESPEED", ImageRendering::OptimizeSpeed},
        {"optimizeQuality", ImageRendering::OptimizeQuality},
        {"optimizequality", ImageRendering::OptimizeQuality},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("image-rendering: ") + value);
      EXPECT_THAT(registry.imageRendering.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, ColorRendering> cases[] = {
        {"auto", ColorRendering::Auto},
        {"optimizeSpeed", ColorRendering::OptimizeSpeed},
        {"optimizespeed", ColorRendering::OptimizeSpeed},
        {"OPTIMIZESPEED", ColorRendering::OptimizeSpeed},
        {"optimizeQuality", ColorRendering::OptimizeQuality},
        {"optimizequality", ColorRendering::OptimizeQuality},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("color-rendering: ") + value);
      EXPECT_THAT(registry.colorRendering.get(), Optional(expected));
    }

    PropertyRegistry invalid;
    EXPECT_THAT(invalid.colorRendering.get(), Optional(ColorRendering::Auto));
    invalid.parseStyle("color-rendering: bogus");
    EXPECT_THAT(invalid.colorRendering.get(), Optional(ColorRendering::Auto));
    EXPECT_THAT(PropertyRegistry::keywordValues("color-rendering"),
                testing::ElementsAre("auto", "optimizespeed", "optimizequality"));
  }

  {
    const std::pair<const char*, ShapeRendering> cases[] = {
        {"auto", ShapeRendering::Auto},
        {"optimizeSpeed", ShapeRendering::OptimizeSpeed},
        {"optimizespeed", ShapeRendering::OptimizeSpeed},
        {"crispEdges", ShapeRendering::CrispEdges},
        {"crispedges", ShapeRendering::CrispEdges},
        {"CRISPEDGES", ShapeRendering::CrispEdges},
        {"geometricPrecision", ShapeRendering::GeometricPrecision},
        {"geometricprecision", ShapeRendering::GeometricPrecision},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("shape-rendering: ") + value);
      EXPECT_THAT(registry.shapeRendering.get(), Optional(expected));
    }

    PropertyRegistry invalid;
    EXPECT_THAT(invalid.shapeRendering.get(), Optional(ShapeRendering::Auto));
    invalid.parseStyle("shape-rendering: bogus");
    EXPECT_THAT(invalid.shapeRendering.get(), Optional(ShapeRendering::Auto));
    EXPECT_THAT(PropertyRegistry::keywordValues("shape-rendering"),
                testing::ElementsAre("auto", "optimizespeed", "crispedges", "geometricprecision"));
  }

  {
    const std::pair<const char*, TextRendering> cases[] = {
        {"auto", TextRendering::Auto},
        {"optimizeSpeed", TextRendering::OptimizeSpeed},
        {"optimizespeed", TextRendering::OptimizeSpeed},
        {"optimizeLegibility", TextRendering::OptimizeLegibility},
        {"optimizelegibility", TextRendering::OptimizeLegibility},
        {"OPTIMIZELEGIBILITY", TextRendering::OptimizeLegibility},
        {"geometricPrecision", TextRendering::GeometricPrecision},
        {"geometricprecision", TextRendering::GeometricPrecision},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("text-rendering: ") + value);
      EXPECT_THAT(registry.textRendering.get(), Optional(expected));
    }

    PropertyRegistry invalid;
    EXPECT_THAT(invalid.textRendering.get(), Optional(TextRendering::Auto));
    invalid.parseStyle("text-rendering: bogus");
    EXPECT_THAT(invalid.textRendering.get(), Optional(TextRendering::Auto));
    EXPECT_THAT(
        PropertyRegistry::keywordValues("text-rendering"),
        testing::ElementsAre("auto", "optimizespeed", "optimizelegibility", "geometricprecision"));
  }

  {
    PropertyRegistry parent;
    parent.parseStyle(
        "color-rendering: optimizeSpeed; shape-rendering: crispEdges; "
        "text-rendering: optimizeLegibility");
    PropertyRegistry inherited = PropertyRegistry().inheritFrom(parent);
    EXPECT_THAT(inherited.colorRendering.get(), Optional(ColorRendering::OptimizeSpeed));
    EXPECT_THAT(inherited.shapeRendering.get(), Optional(ShapeRendering::CrispEdges));
    EXPECT_THAT(inherited.textRendering.get(), Optional(TextRendering::OptimizeLegibility));

    PropertyRegistry overridden;
    overridden.parseStyle(
        "color-rendering: optimizeQuality; shape-rendering: geometricPrecision; "
        "text-rendering: geometricPrecision");
    overridden = overridden.inheritFrom(parent);
    EXPECT_THAT(overridden.colorRendering.get(), Optional(ColorRendering::OptimizeQuality));
    EXPECT_THAT(overridden.shapeRendering.get(), Optional(ShapeRendering::GeometricPrecision));
    EXPECT_THAT(overridden.textRendering.get(), Optional(TextRendering::GeometricPrecision));
  }

  {
    const std::pair<const char*, FillRule> cases[] = {
        {"nonzero", FillRule::NonZero},
        {"evenodd", FillRule::EvenOdd},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("fill-rule: ") + value);
      EXPECT_THAT(registry.fillRule.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, ClipRule> cases[] = {
        {"nonzero", ClipRule::NonZero},
        {"evenodd", ClipRule::EvenOdd},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("clip-rule: ") + value);
      EXPECT_THAT(registry.clipRule.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, ColorInterpolationFilters> cases[] = {
        {"sRGB", ColorInterpolationFilters::SRGB},
        {"linearRGB", ColorInterpolationFilters::LinearRGB},
        {"auto", ColorInterpolationFilters::LinearRGB},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("color-interpolation-filters: ") + value);
      EXPECT_THAT(registry.colorInterpolationFilters.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, StrokeLinecap> cases[] = {
        {"butt", StrokeLinecap::Butt},
        {"round", StrokeLinecap::Round},
        {"square", StrokeLinecap::Square},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("stroke-linecap: ") + value);
      EXPECT_THAT(registry.strokeLinecap.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, StrokeLinejoin> cases[] = {
        {"miter", StrokeLinejoin::Miter},
        {"round", StrokeLinejoin::Round},
        {"bevel", StrokeLinejoin::Bevel},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("stroke-linejoin: ") + value);
      EXPECT_THAT(registry.strokeLinejoin.get(), Optional(expected));
    }
  }

  {
    const std::pair<const char*, PointerEvents> cases[] = {
        {"auto", PointerEvents::Auto},
        {"none", PointerEvents::None},
        {"bounding-box", PointerEvents::BoundingBox},
        {"visiblePainted", PointerEvents::VisiblePainted},
        {"visible", PointerEvents::Visible},
        {"painted", PointerEvents::Painted},
        {"fill", PointerEvents::Fill},
        {"stroke", PointerEvents::Stroke},
        {"all", PointerEvents::All},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("pointer-events: ") + value);
      EXPECT_THAT(registry.pointerEvents.get(), Optional(expected));
    }
  }
}

TEST(PropertyRegistry, InvalidVerticalGlyphAliasPreservesEarlierDeclaration) {
  for (const char* invalid : {"180", "270deg", "1.5708rad", "upright"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle(std::string("glyph-orientation-vertical: 0; glyph-orientation-vertical: ") +
                        invalid);
    EXPECT_THAT(registry.textOrientation.get(), Optional(TextOrientation::Upright));
  }
}

TEST(PropertyRegistry, InvalidStrokeLinejoinPreservesEarlierDeclaration) {
  for (const char* invalid : {"arcs", "miter-clip"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle(std::string("stroke-linejoin: round; stroke-linejoin: ") + invalid);
    EXPECT_THAT(registry.strokeLinejoin.get(), Optional(StrokeLinejoin::Round));
  }
}

TEST(PropertyRegistry, DisplayAcceptsEveryValueOfCssDisplay) {
  struct Case {
    std::string_view value;
    std::string_view computed;
  };
  // The shortest form of each value is from the table in CSS Display 3 section 2.
  constexpr Case kCases[] = {
      {"block", "block"},
      {"inline", "inline"},
      {"run-in", "run-in"},
      {"flow", "block"},
      {"flow-root", "flow-root"},
      {"table", "table"},
      {"flex", "flex"},
      {"grid", "grid"},
      {"ruby", "ruby"},
      {"list-item", "list-item"},
      {"none", "none"},
      {"contents", "contents"},
      {"table-row-group", "table-row-group"},
      {"table-header-group", "table-header-group"},
      {"table-footer-group", "table-footer-group"},
      {"table-row", "table-row"},
      {"table-cell", "table-cell"},
      {"table-column-group", "table-column-group"},
      {"table-column", "table-column"},
      {"table-caption", "table-caption"},
      {"ruby-base", "ruby-base"},
      {"ruby-text", "ruby-text"},
      {"ruby-base-container", "ruby-base-container"},
      {"ruby-text-container", "ruby-text-container"},
      {"inline-block", "inline-block"},
      {"inline-table", "inline-table"},
      {"inline-flex", "inline-flex"},
      {"inline-grid", "inline-grid"},

      {"block flow", "block"},
      {"block flow-root", "flow-root"},
      {"block table", "table"},
      {"block flex", "flex"},
      {"block grid", "grid"},
      {"block ruby", "block ruby"},
      {"inline flow", "inline"},
      {"inline flow-root", "inline-block"},
      {"inline table", "inline-table"},
      {"inline flex", "inline-flex"},
      {"inline grid", "inline-grid"},
      {"inline ruby", "ruby"},
      {"run-in flow", "run-in"},
      {"run-in flow-root", "run-in flow-root"},
      {"run-in table", "run-in table"},
      {"run-in flex", "run-in flex"},
      {"run-in grid", "run-in grid"},
      {"run-in ruby", "run-in ruby"},

      {"block list-item", "list-item"},
      {"flow list-item", "list-item"},
      {"block flow list-item", "list-item"},
      {"flow-root list-item", "flow-root list-item"},
      {"block flow-root list-item", "flow-root list-item"},
      {"inline list-item", "inline list-item"},
      {"inline flow list-item", "inline list-item"},
      {"inline flow-root list-item", "inline flow-root list-item"},
      {"run-in list-item", "run-in list-item"},
      {"run-in flow list-item", "run-in list-item"},
      {"run-in flow-root list-item", "run-in flow-root list-item"},

      // The keywords can be in any order, and their case does not matter.
      {"flex block", "flex"},
      {"flow-root inline", "inline-block"},
      {"ruby  block", "block ruby"},
      {"list-item inline flow-root", "inline flow-root list-item"},
      {"flow-root list-item inline", "inline flow-root list-item"},
      {"list-item flow block", "list-item"},
      {"Inline-FLEX", "inline-flex"},
      {"BLOCK Grid", "grid"},
      {"inline/**/flex", "inline-flex"},

      // Browsers also accept these names from before the flexbox standard.
      {"-webkit-box", "-webkit-box"},
      {"-webkit-inline-box", "-webkit-inline-box"},
      {"-webkit-flex", "flex"},
      {"-webkit-inline-flex", "inline-flex"},
  };

  for (const auto& [value, computed] : kCases) {
    SCOPED_TRACE(value);
    const auto declarations = css::CSS::ParseStyleAttribute("display: " + std::string(value));
    ASSERT_THAT(declarations, testing::SizeIs(1));
    PropertyRegistry registry;
    EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity()), Eq(std::nullopt));
    ASSERT_TRUE(registry.display.isSpecified());
    std::ostringstream text;
    text << registry.display.get().value();
    EXPECT_THAT(text.str(), Eq(computed));
  }
}

TEST(PropertyRegistry, DisplayDropsOtherValues) {
  constexpr std::string_view kValues[] = {
      "invalid", "flexbox", "-moz-box", "-webkit-grid", "1", "'block'", "block, flex", "flex()",

      // Values with one keyword only.
      "none flow", "none list-item", "table-row flow", "block table-cell", "inline-block flow",
      "inline inline-flex", "grid inline-grid", "block -webkit-box", "contents list-item",
      "block contents",

      // Two keywords of the same kind.
      "block block", "block inline", "inline run-in", "flow flow", "flow flow-root", "flex grid",
      "table ruby", "list-item list-item", "list-item block block", "block list-item block",
      "flow list-item flow", "block flow list-item flow",

      // A list item has no other inner layout.
      "flex list-item", "list-item grid", "table list-item", "inline ruby list-item"};

  for (const std::string_view value : kValues) {
    SCOPED_TRACE(value);
    const auto declarations = css::CSS::ParseStyleAttribute("display: " + std::string(value));
    ASSERT_THAT(declarations, testing::SizeIs(1));
    PropertyRegistry registry;
    EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity()),
                ParseErrorIs("Invalid display value"));
    EXPECT_FALSE(registry.display.isSpecified());
  }
}

TEST(PropertyRegistry, DisplayAnchorVisibilityOverflowAndPointerEventsErrors) {
  {
    const std::pair<const char*, Display> cases[] = {
        {"inline", Display::Inline},
        {"block", Display::Block},
        {"list-item", Display::ListItem},
        {"inline-block", Display::InlineBlock},
        {"table", Display::Table},
        {"inline-table", Display::InlineTable},
        {"table-row-group", Display::TableRowGroup},
        {"table-header-group", Display::TableHeaderGroup},
        {"table-footer-group", Display::TableFooterGroup},
        {"table-row", Display::TableRow},
        {"table-column-group", Display::TableColumnGroup},
        {"table-column", Display::TableColumn},
        {"table-cell", Display::TableCell},
        {"table-caption", Display::TableCaption},
        {"none", Display::None},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("display: ") + value);
      EXPECT_THAT(registry.display.get(), Optional(expected));
    }
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("display: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid display value"));
  }

  {
    const std::pair<const char*, TextAnchor> cases[] = {
        {"start", TextAnchor::Start},
        {"middle", TextAnchor::Middle},
        {"end", TextAnchor::End},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("text-anchor: ") + value);
      EXPECT_THAT(registry.textAnchor.get(), Optional(expected));
    }
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("text-anchor: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid text-anchor value"));
  }

  {
    const std::pair<const char*, Visibility> cases[] = {
        {"visible", Visibility::Visible},
        {"hidden", Visibility::Hidden},
        {"collapse", Visibility::Collapse},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("visibility: ") + value);
      EXPECT_THAT(registry.visibility.get(), Optional(expected));
    }
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("visibility: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid visibility value"));
  }

  {
    const std::pair<const char*, Overflow> cases[] = {
        {"visible", Overflow::Visible},
        {"hidden", Overflow::Hidden},
        {"scroll", Overflow::Scroll},
        {"auto", Overflow::Auto},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("overflow: ") + value);
      EXPECT_THAT(registry.overflow.get(), Optional(expected));
    }
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("overflow: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid overflow value"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("pointer-events: visibleFill");
    EXPECT_THAT(registry.pointerEvents.get(), Optional(PointerEvents::VisibleFill));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("pointer-events: visibleStroke");
    EXPECT_THAT(registry.pointerEvents.get(), Optional(PointerEvents::VisibleStroke));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("pointer-events: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid pointer-events"));
  }

  {
    const auto invalidCases = {
        "isolation: invalid",       "dominant-baseline: invalid",
        "mix-blend-mode: invalid",  "writing-mode: invalid",
        "fill-rule: invalid",       "color-interpolation-filters: invalid",
        "clip-rule: invalid",       "stroke-linecap: invalid",
        "stroke-linejoin: invalid",
    };

    for (const char* property : invalidCases) {
      PropertyRegistry registry;
      css::Declaration declaration = css::CSS::ParseStyleAttribute(property).at(0);
      EXPECT_TRUE(registry.parseProperty(declaration, Specificity()).has_value());
    }
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("text-decoration: overline line-through");
    EXPECT_THAT(registry.textDecoration.get(),
                Optional(TextDecoration::Overline | TextDecoration::LineThrough));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("text-decoration: none");
    EXPECT_THAT(registry.textDecoration.get(), Optional(TextDecoration::None));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: 2px");
    EXPECT_THAT(registry.baselineShift.get(),
                Optional(BaselineShift(Lengthd(2, Lengthd::Unit::Px))));
  }
}

TEST(PropertyRegistry, PointerEventsAutoIsValid) {
  PropertyRegistry registry;
  const css::Declaration declaration = css::CSS::ParseStyleAttribute("pointer-events: auto").at(0);

  EXPECT_EQ(registry.parseProperty(declaration, Specificity()), std::nullopt);
}

TEST(PropertyRegistry, CursorKeywordIsTyped) {
  const std::pair<const char*, CursorType> cases[] = {
      {"auto", CursorType::Auto},
      {"default", CursorType::Default},
      {"none", CursorType::None},
      {"context-menu", CursorType::ContextMenu},
      {"help", CursorType::Help},
      {"pointer", CursorType::Pointer},
      {"progress", CursorType::Progress},
      {"wait", CursorType::Wait},
      {"cell", CursorType::Cell},
      {"crosshair", CursorType::Crosshair},
      {"text", CursorType::Text},
      {"vertical-text", CursorType::VerticalText},
      {"alias", CursorType::Alias},
      {"copy", CursorType::Copy},
      {"move", CursorType::Move},
      {"no-drop", CursorType::NoDrop},
      {"not-allowed", CursorType::NotAllowed},
      {"grab", CursorType::Grab},
      {"grabbing", CursorType::Grabbing},
      {"e-resize", CursorType::EResize},
      {"n-resize", CursorType::NResize},
      {"ne-resize", CursorType::NEResize},
      {"nw-resize", CursorType::NWResize},
      {"s-resize", CursorType::SResize},
      {"se-resize", CursorType::SEResize},
      {"sw-resize", CursorType::SWResize},
      {"w-resize", CursorType::WResize},
      {"ew-resize", CursorType::EWResize},
      {"ns-resize", CursorType::NSResize},
      {"nesw-resize", CursorType::NESWResize},
      {"nwse-resize", CursorType::NWSEResize},
      {"col-resize", CursorType::ColResize},
      {"row-resize", CursorType::RowResize},
      {"all-scroll", CursorType::AllScroll},
      {"zoom-in", CursorType::ZoomIn},
      {"zoom-out", CursorType::ZoomOut},
      {"PoInTeR", CursorType::Pointer},
  };

  for (const auto& [value, expected] : cases) {
    PropertyRegistry registry;
    registry.parseStyle(std::string("cursor: ") + value);
    EXPECT_THAT(registry.cursor.get(), Optional(testing::Field(&Cursor::fallback, expected)));
  }

  PropertyRegistry invalidRegistry;
  const css::Declaration invalid = css::CSS::ParseStyleAttribute("cursor: bogus").at(0);
  EXPECT_THAT(invalidRegistry.parseProperty(invalid, Specificity()),
              ParseErrorIs("Invalid cursor value"));

  PropertyRegistry attributeRegistry;
  EXPECT_THAT(attributeRegistry.parsePresentationAttribute("cursor", "url(attr.cur) 1 2, copy"),
              ParseResultIs(true));
  ASSERT_TRUE(attributeRegistry.cursor.get().has_value());
  const Cursor attributeCursor = *attributeRegistry.cursor.get();
  EXPECT_EQ(attributeCursor.images,
            std::vector<CursorImage>({CursorImage{RcString("attr.cur"), Vector2d(1.0, 2.0)}}));
  EXPECT_EQ(attributeCursor.fallback, CursorType::Copy);
}

TEST(PropertyRegistry, CursorUrlFallbackListIsTyped) {
  PropertyRegistry registry;
  const css::Declaration declaration =
      css::CSS::ParseStyleAttribute(R"(cursor: url(first.cur) 4 5, url("second.cur"), pointer)")
          .at(0);
  EXPECT_EQ(registry.parseProperty(declaration, Specificity()), std::nullopt);

  ASSERT_TRUE(registry.cursor.get().has_value());
  const Cursor cursor = *registry.cursor.get();
  ASSERT_EQ(cursor.images.size(), 2u);
  EXPECT_EQ(cursor.images[0].url, "first.cur");
  EXPECT_EQ(cursor.images[0].hotspot, Vector2d(4.0, 5.0));
  EXPECT_EQ(cursor.images[1].url, "second.cur");
  EXPECT_EQ(cursor.images[1].hotspot, std::nullopt);
  EXPECT_EQ(cursor.fallback, CursorType::Pointer);

  for (const char* invalidValue : {"url(first.cur)", "url(first.cur) 4, pointer"}) {
    PropertyRegistry invalidRegistry;
    const css::Declaration invalid =
        css::CSS::ParseStyleAttribute(std::string("cursor: ") + invalidValue).at(0);
    EXPECT_TRUE(invalidRegistry.parseProperty(invalid, Specificity()).has_value());
  }
}

TEST(PropertyRegistry, CursorImageSetIsTyped) {
  const css::Declaration declaration =
      css::CSS::ParseStyleAttribute(
          R"(cursor: image-set("a.png", url(b.png) 2x type("image/png"),
                               url('c.avif')type( 'image/avif' )288dpi) 2 3, url(d.cur), pointer)")
          .at(0);
  PropertyRegistry registry;
  EXPECT_THAT(registry.parseProperty(declaration, Specificity()), testing::Eq(std::nullopt));
  EXPECT_TRUE(PropertyRegistry::supportsDeclaration(declaration));

  const Cursor expected{.images = {{.hotspot = Vector2d(2.0, 3.0),
                                    .imageSet = {{.url = RcString("a.png")},
                                                 {.url = RcString("b.png"),
                                                  .resolution = 2.0,
                                                  .type = RcString("image/png")},
                                                 {.url = RcString("c.avif"),
                                                  .resolution = 3.0,
                                                  .type = RcString("image/avif")}}},
                                   {.url = RcString("d.cur")}},
                        .fallback = CursorType::Pointer};
  EXPECT_THAT(registry.cursor.get(), Optional(expected));
}

TEST(PropertyRegistry, CursorImageSetNamesIgnoreCaseAndAcceptThePrefix) {
  const Cursor expected{.images = {{.imageSet = {{.url = RcString("a.png"),
                                                  .resolution = 1.0,
                                                  .type = RcString("image/png")}}}}};
  for (const char* name : {"image-set", "Image-SET", "-webkit-image-set"}) {
    SCOPED_TRACE(name);
    PropertyRegistry registry;
    registry.parseStyle(std::string("cursor: ") + name + "('a.png' 1X TYPE('image/png')), auto");
    EXPECT_THAT(registry.cursor.get(), Optional(expected));
  }
}

TEST(PropertyRegistry, CursorImageSetResolutionUnits) {
  const std::pair<const char*, double> cases[] = {
      {"0x", 0.0},     {"1.5x", 1.5},    {"2dppx", 2.0},
      {"192DPI", 2.0}, {"96dpcm", 2.54}, {"1e999dpcm", std::numeric_limits<double>::max()},
  };
  for (const auto& [resolution, dppx] : cases) {
    SCOPED_TRACE(resolution);
    PropertyRegistry registry;
    registry.parseStyle(std::string("cursor: image-set('a.png' ") + resolution + "), auto");
    ASSERT_THAT(registry.cursor.get(),
                Optional(testing::Field(&Cursor::images, testing::SizeIs(1))));
    EXPECT_THAT(registry.cursor.get()->images[0].imageSet,
                testing::ElementsAre(testing::Field(&CursorImageSetOption::resolution,
                                                    Optional(testing::DoubleEq(dppx)))));
  }
}

// Repeated resolutions and unsupported types only matter when an option is chosen, which needs to
// know what the host supports. They do not make the declaration invalid.
TEST(PropertyRegistry, CursorImageSetKeepsOptionsThatSelectionSkips) {
  PropertyRegistry registry;
  registry.parseStyle(
      "cursor: image-set('a' type('image/unknown'), 'b' type('not a type'), 'c' 2x, 'd' 2x, "
      "'' 192dpi), auto");
  const Cursor expected{
      .images = {{.imageSet = {{.url = RcString("a"), .type = RcString("image/unknown")},
                               {.url = RcString("b"), .type = RcString("not a type")},
                               {.url = RcString("c"), .resolution = 2.0},
                               {.url = RcString("d"), .resolution = 2.0},
                               {.url = RcString(""), .resolution = 2.0}}}}};
  EXPECT_THAT(registry.cursor.get(), Optional(expected));
}

TEST(PropertyRegistry, CursorImageSetRejectsInvalidOptions) {
  for (const char* arguments :
       {// Missing or misplaced options.
        "", " ", ",", "'a',", ",'a'", "'a',,'b'", "'a' 'b'", "'a' 1x url(b)", "1x", "1x 'a'",
        "type('image/png') 'a'",
        // Resolutions.
        "'a' -1x", "'a' -96dpi", "'a' 2", "'a' 2px", "'a' 2pid", "'a' 1x 1x", "'a' 1x 2dppx",
        "'a' infinite", "'a' calc(2 - 1)",
        // Types.
        "'a' type()", "'a' type(image/png)", "'a' type(url('image/png'))",
        "'a' type('image/png' 'image/png')", "'a' type('image/png') type('image/png')",
        "'a' 1xtype('image/png')", "'a' format('image/png')",
        // Images other than URLs.
        "none", "url('a' b)", "linear-gradient(red, blue) 1x", "image('a') 1x", "image-set('a') 2x",
        "-webkit-image-set('a') 2x", "'a' 1x, image-set('b' 1x) 2x"}) {
    SCOPED_TRACE(arguments);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("cursor: image-set(") + arguments + "), auto")
            .at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid image-set() value"));
    EXPECT_THAT(registry.cursor.getStoredValue(), testing::IsNull());
  }
}

TEST(PropertyRegistry, CursorImageSetErrorPointsAtTheInvalidPart) {
  const auto errorOffset = [](std::string_view style) -> std::optional<std::size_t> {
    PropertyRegistry registry;
    const auto error =
        registry.parseProperty(css::CSS::ParseStyleAttribute(style).at(0), Specificity());
    return error ? error->range.start.offset : std::nullopt;
  };
  EXPECT_THAT(errorOffset("cursor: image-set('a' 1x, 'b' -2x), auto"), Optional(Eq(30u)));
  EXPECT_THAT(errorOffset("cursor: url(a), image-set('a',), auto"), Optional(Eq(16u)));
}

TEST(PropertyRegistry, CursorImageSetNeedsCommaAndFallbackKeyword) {
  const std::pair<const char*, const char*> cases[] = {
      {"image-set('a' 1x)", "Cursor image must be followed by a comma and fallback keyword"},
      {"image-set('a' 1x) auto", "Cursor image must be followed by a comma and fallback keyword"},
      {"image-set('a' 1x) 4, auto", "Cursor hotspot requires two numbers"},
      {"image-set('a' 1x),", "Invalid cursor value"},
  };
  for (const auto& [value, reason] : cases) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("cursor: ") + value).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()), ParseErrorIs(reason));
  }
}

TEST(PropertyRegistry, CursorRejectsImageFunctionsOtherThanImageSet) {
  for (const char* image : {"imageset('a' 1x)", "-moz-image-set('a' 1x)", "image('a')",
                            "linear-gradient(red, blue)", "cross-fade(url(a), url(b))"}) {
    SCOPED_TRACE(image);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("cursor: ") + image + ", auto").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid cursor value"));
  }
}

TEST(PropertyRegistry, CursorImageSetFollowsTheCascade) {
  const Cursor imageSet{.images = {{.imageSet = {{.url = RcString("a"), .resolution = 2.0}}}},
                        .fallback = CursorType::Copy};

  PropertyRegistry invalidLast;
  invalidLast.parseStyle("cursor: image-set('a' 2x), copy; cursor: image-set('b' -2x), move");
  EXPECT_THAT(invalidLast.cursor.get(), Optional(imageSet));

  PropertyRegistry validLast;
  validLast.parseStyle("cursor: url(b), move; cursor: image-set('a' 2x), copy");
  EXPECT_THAT(validLast.cursor.get(), Optional(imageSet));

  PropertyRegistry attribute;
  EXPECT_THAT(attribute.parsePresentationAttribute("cursor", "image-set('a' 2x), copy"),
              ParseResultIs(true));
  EXPECT_THAT(attribute.cursor.get(), Optional(imageSet));

  PropertyRegistry child;
  EXPECT_THAT(child.inheritFrom(attribute).cursor.get(), Optional(imageSet));
}

TEST(PropertyRegistry, CursorDeclarationKeySeesImageSetOptions) {
  const auto parse = [](std::string_view options) {
    PropertyRegistry registry;
    registry.parseStyle("cursor: image-set(" + std::string(options) + "), auto");
    return registry;
  };
  const PropertyRegistry base = parse("'a' 1x");
  ASSERT_THAT(base.localDeclarationKey(), Optional(testing::_));
  EXPECT_THAT(parse("'a' 1dppx").localDeclarationKey(), Eq(base.localDeclarationKey()));
  for (const char* options : {"'a'", "'b' 1x", "'a' 2x", "'a' 1x type('')", "'a' 1x, 'a' 1x"}) {
    SCOPED_TRACE(options);
    EXPECT_THAT(parse(options).localDeclarationKey(), testing::Ne(base.localDeclarationKey()));
    EXPECT_FALSE(parse(options).exactlyEquals(base));
  }
}

TEST(PropertyRegistry, ComplexPropertyBytesChargesCursorImages) {
  PropertyRegistry registry;
  Cursor cursor;
  cursor.images.reserve(4);
  cursor.images.push_back(CursorImage{RcString("a.png"), std::nullopt});
  cursor.images.push_back(CursorImage{});
  cursor.images[1].imageSet.reserve(8);
  cursor.images[1].imageSet.push_back({.url = RcString("b.png"), .type = RcString("image/png")});
  const std::size_t imageCapacity = cursor.images.capacity();
  const std::size_t optionCapacity = cursor.images[1].imageSet.capacity();
  registry.cursor.set(std::move(cursor), Specificity());

  // Text is shared by every copy of the style, so it is not included.
  EXPECT_EQ(registry.complexPropertyBytes(),
            imageCapacity * sizeof(CursorImage) + optionCapacity * sizeof(CursorImageSetOption));
}

// CSS Shapes 1 section 3.1: data that does not follow the path grammar makes `path()` invalid.
TEST(PropertyRegistry, PathDataPropertyGrammar) {
  const auto supports = [](std::string_view value) {
    return PropertyRegistry::supportsDeclaration(
        css::CSS::ParseStyleAttribute("d: " + std::string(value)).at(0));
  };
  for (const std::string_view valid : {
           R"(path("M1 2H3V4Z"))",
           R"(PATH('M1 2H3V4Z'))",
           R"(path( "m1,2 h3 v4 z" ))",
           R"(path(/**/"M1 2H3V4Z"/**/))",
           R"(path("M1 2H3V4Z")",
           R"(path("M1 2"))",
           R"(path(""))",
           R"(path(" "))",
           R"("M1 2H3V4Z")",
           R"("M1 2H3V4Z X")",
           "none",
           "NONE",
           "initial",
       }) {
    EXPECT_TRUE(supports(valid)) << valid;
  }
  for (const std::string_view invalid : {
           "path()",
           "path(M1 2H3V4Z)",
           "path(none)",
           R"(path(nonzero, "M1 2H3V4Z"))",
           R"(path(evenodd, "M1 2H3V4Z"))",
           R"(path(evenodd "M1 2H3V4Z"))",
           R"(path("M1 2H3V4Z", "M0 0H9"))",
           R"(path("M1 2H3V4Z" "M0 0H9"))",
           R"(path("M1 2H3V4Z",))",
           R"(path(url("M1 2H3V4Z")))",
           R"(path("M1 2H3V4Z") none)",
           R"(path("M1 2H3V4Z") path("M1 2H3V4Z"))",
           R"(path("M1 2H3V4Z"), none)",
           R"(path("M1 2H3V4Z X"))",
           R"(path("M1 2H3V4Z L 5"))",
           R"(path("M1 2H3V4Z M"))",
           R"(path("M1 2H3V4Z,"))",
           R"(path("M1 2A5 5 0 2 1 3 3"))",
           R"(path("X"))",
           R"(path("1 2"))",
           R"(path("L1 2"))",
           R"(shape("M1 2H3V4Z"))",
       }) {
    EXPECT_FALSE(supports(invalid)) << invalid;
  }
}

TEST(PropertyRegistry, SupportsRenderingHintsWithValidValues) {
  const auto supports = [](std::string_view style) {
    return PropertyRegistry::supportsDeclaration(css::CSS::ParseStyleAttribute(style).at(0));
  };
  EXPECT_TRUE(supports("shape-rendering: crispEdges"));
  EXPECT_TRUE(supports("text-rendering: optimizeLegibility"));
  EXPECT_TRUE(supports("color-rendering: optimizeQuality"));
  EXPECT_FALSE(supports("shape-rendering: smooth"));
  EXPECT_FALSE(supports("glyph-orientation-horizontal: 0deg")) << "accepted without being parsed";
}

TEST(PropertyRegistry, SupportsColorSchemeValues) {
  const auto supports = [](std::string_view value) {
    return PropertyRegistry::supportsDeclaration(
        css::CSS::ParseStyleAttribute("color-scheme: " + std::string(value)).at(0));
  };
  for (const std::string_view value :
       {"normal", "light", "dark", "light dark", "dark light", "DARK", "only light", "light only",
        "only light dark", "light dark only", "sepia", "none", "--x", "light sepia dark",
        "light light", "inherit", "initial", "unset", "var(--x)"}) {
    EXPECT_TRUE(supports(value)) << value;
  }
  for (const std::string_view value : {"only",
                                       "only only",
                                       "only normal",
                                       "normal only",
                                       "normal dark",
                                       "light normal",
                                       "light only dark",
                                       "only light only",
                                       "light, dark",
                                       "light default",
                                       "default",
                                       "light inherit",
                                       "light initial",
                                       "light unset",
                                       "light revert",
                                       "light revert-layer",
                                       "5",
                                       "\"dark\"",
                                       "light 5",
                                       "light / dark"}) {
    EXPECT_FALSE(supports(value)) << value;
  }
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("color-scheme"));
}

TEST(PropertyRegistry, ColorSchemeKeepsItsNamesAndInherits) {
  PropertyRegistry parent;
  EXPECT_THAT(parent.colorScheme.get(), Optional(ToStringIs("normal")));
  const std::pair<const char*, const char*> cases[] = {
      {"dark light", "dark light"},
      {"only Dark", "dark only"},
      {"light sepia only", "light sepia only"},
      {"NORMAL", "normal"},
      {"dark", "dark"},
  };
  for (const auto& [value, expected] : cases) {
    SCOPED_TRACE(value);
    parent.parseStyle(std::string("color-scheme: ") + value);
    EXPECT_THAT(parent.colorScheme.get(), Optional(ToStringIs(expected)));
  }
  parent.parseStyle("color-scheme: light only dark");
  EXPECT_THAT(parent.colorScheme.get(), Optional(ToStringIs("dark"))) << "invalid, so ignored";

  EXPECT_THAT(PropertyRegistry().inheritFrom(parent).colorScheme.get(),
              Optional(ToStringIs("dark")));
  PropertyRegistry child;
  child.parseStyle("color-scheme: initial");
  EXPECT_THAT(child.inheritFrom(parent).colorScheme.get(), Optional(ToStringIs("normal")));
}

TEST(PropertyRegistry, ColorSchemeIsPartOfTheStyleKeyAndSize) {
  const auto parse = [](std::string_view style) {
    PropertyRegistry registry;
    registry.parseStyle(style);
    return registry;
  };
  const PropertyRegistry light = parse("color-scheme: light");
  ASSERT_THAT(light.localDeclarationKey(), Optional(testing::_));
  EXPECT_THAT(parse("color-scheme: light").localDeclarationKey(), Eq(light.localDeclarationKey()));
  for (const char* style : {"color-scheme: dark", "color-scheme: light only",
                            "color-scheme: light sepia", "color-scheme: light contrast"}) {
    SCOPED_TRACE(style);
    EXPECT_THAT(parse(style).localDeclarationKey(), Ne(light.localDeclarationKey()));
    EXPECT_THAT(parse(style), Ne(light));
  }
  EXPECT_THAT(parse("color-scheme: light sepia").localDeclarationKey(),
              Ne(parse("color-scheme: light contrast").localDeclarationKey()));
  EXPECT_THAT(light.complexPropertyBytes(), Eq(0u));
  EXPECT_THAT(parse("color-scheme: light sepia").complexPropertyBytes(), Ge(2 * sizeof(RcString)));
}

TEST(PropertyRegistry, EmptyComponentDeclarationsReportPropertySpecificErrors) {
  const std::pair<const char*, const char*> cases[] = {
      {"display", "Invalid display value"},
      {"text-anchor", "Invalid text-anchor value"},
      {"isolation", "Invalid isolation value"},
      {"image-rendering", "Invalid image-rendering value"},
      {"color-rendering", "Invalid color-rendering value"},
      {"color-scheme", "Invalid color-scheme value"},
      {"shape-rendering", "Invalid shape-rendering value"},
      {"text-rendering", "Invalid text-rendering value"},
      {"paint-order", "Invalid paint-order value"},
      {"dominant-baseline", "Invalid dominant-baseline value"},
      {"alignment-baseline", "Invalid alignment-baseline value"},
      {"mix-blend-mode", "Invalid mix-blend-mode value"},
      {"writing-mode", "Invalid writing-mode value"},
      {"visibility", "Invalid visibility value"},
      {"overflow", "Invalid overflow value"},
      {"fill-rule", "Invalid fill rule"},
      {"color-interpolation-filters", "Invalid color-interpolation-filters value"},
      {"clip-rule", "Invalid clip-rule value"},
      {"stroke-linecap", "Invalid linecap"},
      {"stroke-linejoin", "Invalid linejoin"},
      {"stroke-miterlimit", "Invalid number"},
      {"pointer-events", "Invalid pointer-events"},
  };

  for (const auto& [property, reason] : cases) {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parseProperty(css::Declaration(property, {}), Specificity()),
                ParseErrorIs(reason))
        << property;
  }
}

TEST(PropertyRegistry, NonIdentSingleTokenDeclarationsReportPropertySpecificErrors) {
  const std::pair<const char*, const char*> cases[] = {
      {"display", "Invalid display value"},
      {"text-anchor", "Invalid text-anchor value"},
      {"isolation", "Invalid isolation value"},
      {"image-rendering", "Invalid image-rendering value"},
      {"color-rendering", "Invalid color-rendering value"},
      {"color-scheme", "Invalid color-scheme value"},
      {"shape-rendering", "Invalid shape-rendering value"},
      {"text-rendering", "Invalid text-rendering value"},
      {"paint-order", "Invalid paint-order value"},
      {"dominant-baseline", "Invalid dominant-baseline value"},
      {"alignment-baseline", "Invalid alignment-baseline value"},
      {"mix-blend-mode", "Invalid mix-blend-mode value"},
      {"writing-mode", "Invalid writing-mode value"},
      {"visibility", "Invalid visibility value"},
      {"overflow", "Invalid overflow value"},
      {"fill-rule", "Invalid fill rule"},
      {"color-interpolation-filters", "Invalid color-interpolation-filters value"},
      {"clip-rule", "Invalid clip-rule value"},
      {"stroke-linecap", "Invalid linecap"},
      {"stroke-linejoin", "Invalid linejoin"},
      {"pointer-events", "Invalid pointer-events"},
  };

  const ComponentValue number(Token(Token::Number(1.0, "1", css::NumberType::Integer), 0));
  for (const auto& [property, reason] : cases) {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parseProperty(css::Declaration(property, {number}), Specificity()),
                ParseErrorIs(reason))
        << property;
  }
}

TEST(PropertyRegistry, PaintOrderGrammar) {
  {
    const std::pair<const char*, PaintOrder> cases[] = {
        {"normal", PaintOrder{}},
        {"stroke",
         PaintOrder{{PaintComponent::Stroke, PaintComponent::Fill, PaintComponent::Markers},
                    false}},
        {"markers fill",
         PaintOrder{{PaintComponent::Markers, PaintComponent::Fill, PaintComponent::Stroke},
                    false}},
        {"stroke markers fill",
         PaintOrder{{PaintComponent::Stroke, PaintComponent::Markers, PaintComponent::Fill},
                    false}},
    };

    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("paint-order: ") + value);
      EXPECT_THAT(registry.paintOrder.get(), Optional(expected)) << value;
    }
  }

  {
    const char* invalidCases[] = {
        "paint-order: ",
        "paint-order: fill fill",
        "paint-order: stroke stroke",
        "paint-order: markers markers",
        "paint-order: fill stroke markers fill",
        "paint-order: fill / stroke",
        "paint-order: bogus",
        "paint-order: normal fill",
    };

    for (const char* property : invalidCases) {
      PropertyRegistry registry;
      css::Declaration declaration = css::CSS::ParseStyleAttribute(property).at(0);
      EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                  ParseErrorIs("Invalid paint-order value"))
          << property;
    }
  }
}

/// SVG 2 gives `paint-order` the computed value "as specified", so a list is not `normal`, also if
/// it paints in the same order.
TEST(PropertyRegistry, PaintOrderKeepsNormalApartFromAList) {
  const auto parsed = [](std::string_view value) {
    PropertyRegistry registry;
    registry.parseStyle("paint-order: " + std::string(value));
    return registry.paintOrder.get();
  };
  EXPECT_THAT(parsed("normal"), Eq(PropertyRegistry().paintOrder.get()));
  for (const std::string_view value : {"fill", "fill stroke", "fill stroke markers"}) {
    SCOPED_TRACE(value);
    EXPECT_THAT(parsed(value), Ne(parsed("normal")));
    EXPECT_THAT(parsed(value), Eq(parsed("fill")));
  }
}

/// Checks the `none | <url>` grammar of the reference property \p name, stored in \p member.
template <typename PropertyT>
void ExpectReferenceGrammar(std::string_view name, PropertyT PropertyRegistry::* member) {
  SCOPED_TRACE(name);
  const std::string property(name);
  for (const std::string value : {"url(#m)", "url(\"#m\")", "url('#m')", "url( \"#m\" )"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(property + ": " + value);
    EXPECT_THAT((registry.*member).get(), Optional(Reference("#m")));
  }

  // `none` sets the property, so it overrides an inherited reference, to no reference.
  PropertyRegistry none;
  none.parseStyle(property + ": url(#m); " + property + ": none");
  EXPECT_THAT((none.*member).state, Eq(PropertyState::Set));
  EXPECT_THAT((none.*member).get(), Eq(std::nullopt));

  // A declaration with tokens after the value is invalid and ignored.
  for (const std::string value :
       {"url(#n) junk", "url(\"#n\") url(#o)", "none url(#n)", "url(#n),", "nonsense"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(property + ": url(#m); " + property + ": " + value);
    EXPECT_THAT((registry.*member).get(), Optional(Reference("#m")));
  }
}

TEST(PropertyRegistry, ReferencePropertiesAcceptNoneAndQuotedUrls) {
  ExpectReferenceGrammar("marker-start", &PropertyRegistry::markerStart);
  ExpectReferenceGrammar("marker-mid", &PropertyRegistry::markerMid);
  ExpectReferenceGrammar("marker-end", &PropertyRegistry::markerEnd);
}

TEST(PropertyRegistry, MaskShorthandAndLonghandsParseAllLayers) {
  for (const std::string value :
       {"url(#m) alpha", "url(#m) no-repeat border-box", "url('#m') center / contain",
        "url(#m) 10px 20% / auto", "url(#m), url(#n)", "url(#m) luminance, none",
        "url(#m) add, url(#n) subtract", "url(#m) alpha, 10px", "url(#m), alpha",
        "url(#m), no-repeat url(#n)"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("mask: " + value);
    const auto maskImages = registry.maskImage.get();
    ASSERT_THAT(maskImages, Optional(testing::Not(testing::IsEmpty())));
    EXPECT_THAT(maskImages->front().value, testing::VariantWith<Reference>(Reference("#m")));
  }
  for (const std::string value : {"url(#n) url(#o)", "url(#n) alpha junk", "url(#n),", "url(#n), ,",
                                  "url(#n), url(#o) url(#p)", "url(#n) none"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("mask: url(#m); mask: " + value);
    EXPECT_THAT(registry.maskImage.get(),
                Optional(testing::ElementsAre(MaskImageSource(Reference("#m")))));
  }

  // Verify shorthand sets all eight longhands per layer.
  {
    PropertyRegistry registry;
    registry.parseStyle(
        "mask: url(#a) alpha no-repeat left 10px top 20px / 50% 25% fill-box view-box intersect, "
        "linear-gradient(to right, white, transparent) luminance repeat-x no-clip exclude");
    const auto maskImages = registry.maskImage.get();
    ASSERT_THAT(maskImages, Optional(testing::SizeIs(2)));
    EXPECT_THAT((*maskImages)[0].value, testing::VariantWith<Reference>(Reference("#a")));
    EXPECT_THAT((*maskImages)[1].value, testing::VariantWith<CssLinearGradient>(testing::_));
    EXPECT_THAT(registry.maskMode.get(),
                Optional(testing::ElementsAre(MaskMode::Alpha, MaskMode::Luminance)));
    EXPECT_THAT(registry.maskRepeat.get(),
                Optional(testing::ElementsAre(
                    MaskRepeat{MaskRepeatKeyword::NoRepeat, MaskRepeatKeyword::NoRepeat},
                    MaskRepeat{MaskRepeatKeyword::Repeat, MaskRepeatKeyword::NoRepeat})));
    EXPECT_THAT(
        registry.maskOrigin.get(),
        Optional(testing::ElementsAre(MaskGeometryBox::FillBox, MaskGeometryBox::BorderBox)));
    EXPECT_THAT(registry.maskClip.get(),
                Optional(testing::ElementsAre(MaskGeometryBox::ViewBox, MaskGeometryBox::NoClip)));
    EXPECT_THAT(registry.maskComposite.get(),
                Optional(testing::ElementsAre(MaskComposite::Intersect, MaskComposite::Exclude)));
  }

  // Verify `margin-box` is accepted in the `mask` shorthand as well as `mask-clip`/`mask-origin`.
  {
    PropertyRegistry registry;
    registry.parseStyle("mask: url(#m) margin-box");
    const auto maskImages = registry.maskImage.get();
    ASSERT_THAT(maskImages, Optional(testing::SizeIs(1)));
    EXPECT_THAT((*maskImages)[0].value, testing::VariantWith<Reference>(Reference("#m")));
    EXPECT_THAT(registry.maskOrigin.get(),
                Optional(testing::ElementsAre(MaskGeometryBox::MarginBox)));
    EXPECT_THAT(registry.maskClip.get(),
                Optional(testing::ElementsAre(MaskGeometryBox::MarginBox)));

    PropertyRegistry longhands;
    longhands.parseStyle("mask-origin: margin-box; mask-clip: margin-box");
    EXPECT_THAT(longhands.maskOrigin.get(),
                Optional(testing::ElementsAre(MaskGeometryBox::MarginBox)));
    EXPECT_THAT(longhands.maskClip.get(),
                Optional(testing::ElementsAre(MaskGeometryBox::MarginBox)));
  }

  // Verify gradient transition hints are accepted in `mask` shorthand and gradient stop lists,
  // while leading, trailing, and consecutive transition hints are rejected.
  {
    PropertyRegistry registry;
    registry.parseStyle("mask: url(#m), linear-gradient(white, 50%, black)");
    const auto maskImages = registry.maskImage.get();
    ASSERT_THAT(maskImages, Optional(testing::SizeIs(2)));
    EXPECT_THAT((*maskImages)[0].value, testing::VariantWith<Reference>(Reference("#m")));
    const auto* lin = std::get_if<CssLinearGradient>(&(*maskImages)[1].value);
    ASSERT_THAT(lin, testing::NotNull());
    ASSERT_EQ(lin->stops.size(), 2u);
    EXPECT_THAT(lin->stops[0].transitionHint, testing::Eq(std::nullopt));
    EXPECT_THAT(lin->stops[1].transitionHint, Optional(LengthIs(50.0, Lengthd::Unit::Percent)));

    PropertyRegistry radial;
    radial.parseStyle("mask-image: radial-gradient(white, 25%, gray, 75%, black)");
    const auto radialImages = radial.maskImage.get();
    ASSERT_THAT(radialImages, Optional(testing::SizeIs(1)));
    const auto* rad = std::get_if<CssRadialGradient>(&(*radialImages)[0].value);
    ASSERT_THAT(rad, testing::NotNull());
    ASSERT_EQ(rad->stops.size(), 3u);
    EXPECT_THAT(rad->stops[1].transitionHint, Optional(LengthIs(25.0, Lengthd::Unit::Percent)));
    EXPECT_THAT(rad->stops[2].transitionHint, Optional(LengthIs(75.0, Lengthd::Unit::Percent)));

    for (const std::string_view invalid : {
             "mask-image: linear-gradient(50%, white, black)",
             "mask-image: linear-gradient(white, black, 50%)",
             "mask-image: linear-gradient(white, 25%, 75%, black)",
         }) {
      PropertyRegistry bad;
      bad.parseStyle(invalid);
      EXPECT_THAT(bad.maskImage.get(), testing::Eq(std::nullopt)) << invalid;
    }
  }

  // Verify longhands parse independently and `mask-origin` rejects `no-clip`.
  {
    PropertyRegistry registry;
    registry.parseStyle(
        "mask-image: url(#m), radial-gradient(circle, white, transparent); "
        "mask-mode: alpha, luminance; "
        "mask-repeat: no-repeat, repeat-y; "
        "mask-position: left top, right bottom; "
        "mask-clip: fill-box, no-clip; "
        "mask-origin: view-box, fill-box; "
        "mask-size: 32px 16px, cover; "
        "mask-composite: subtract, add");
    EXPECT_THAT(registry.maskImage.get(), Optional(testing::SizeIs(2)));
    EXPECT_THAT(registry.maskMode.get(),
                Optional(testing::ElementsAre(MaskMode::Alpha, MaskMode::Luminance)));
    EXPECT_THAT(registry.maskComposite.get(),
                Optional(testing::ElementsAre(MaskComposite::Subtract, MaskComposite::Add)));

    const css::Declaration badOrigin = css::CSS::ParseStyleAttribute("mask-origin: no-clip").at(0);
    EXPECT_THAT(registry.parseProperty(badOrigin, Specificity::Override()),
                testing::Ne(std::nullopt));
  }
}

/// \p count copies of \p item, separated by commas.
std::string CommaList(std::string_view item, std::size_t count) {
  std::string result;
  for (std::size_t i = 0; i < count; ++i) {
    result += (i > 0) ? ", " : "";
    result += item;
  }
  return result;
}

TEST(PropertyRegistry, MaskImagesOverTheLimitsStayValidAndAreMarked) {
  const std::string tooManyLayers = CommaList("url(#m)", 1000);
  const std::string tooManyStops = CommaList("white", 1000);
  const std::string tooManyPairs = CommaList("white 0% 10%", kMaxCssGradientStops);
  for (const std::string& declaration :
       {"mask-image: " + tooManyLayers, "mask: " + tooManyLayers,
        "mask-image: linear-gradient(" + tooManyStops + ")",
        "mask-image: radial-gradient(" + tooManyStops + ")",
        "mask-image: linear-gradient(" + tooManyPairs + ")",
        "mask: linear-gradient(" + tooManyStops + ")",
        // The layers that are kept must still show that the list paints something.
        "mask-image: " + CommaList("none", 100) + ", url(#m)"}) {
    SCOPED_TRACE(declaration.substr(0, 48));
    PropertyRegistry registry;
    registry.parseStyle("mask-image: url(#ok)");
    registry.parseStyle(declaration);

    const auto images = registry.maskImage.get();
    ASSERT_THAT(images, testing::Ne(std::nullopt));
    EXPECT_THAT(*images, testing::Not(testing::Contains(MaskImageSource(Reference("#ok")))));
    EXPECT_THAT(images->size(), testing::Le(kMaxRetainedMaskLayers));
    EXPECT_TRUE(MaskImagesExceedLimits(*images));
    EXPECT_TRUE(registry.hasMaskLayers());
    for (const MaskImageSource& image : *images) {
      if (const auto* linear = std::get_if<CssLinearGradient>(&image.value)) {
        EXPECT_THAT(linear->stops, testing::SizeIs(kMaxCssGradientStops + 1));
      }
    }
  }
}

TEST(PropertyRegistry, MaskImagesAtTheLimitsAreNotMarked) {
  PropertyRegistry registry;
  registry.parseStyle("mask-image: " + CommaList("url(#m)", kMaxMaskLayers - 1) +
                      ", linear-gradient(" + CommaList("white", kMaxCssGradientStops) + ")");
  const auto images = registry.maskImage.get();
  ASSERT_THAT(images, Optional(testing::SizeIs(kMaxMaskLayers)));
  EXPECT_FALSE(MaskImagesExceedLimits(*images));
}

TEST(PropertyRegistry, InvalidMaskImagesOverTheLimitsAreStillInvalid) {
  // The error comes after the limit, so the parser must read the values that it does not keep.
  for (const std::string& declaration :
       {"mask-image: " + CommaList("url(#m)", kMaxMaskLayers + 1) + ", 5px",
        "mask: " + CommaList("url(#m)", kMaxMaskLayers + 1) + ", bogus",
        "mask-image: linear-gradient(" + CommaList("white", kMaxCssGradientStops + 1) +
            ", bogus)"}) {
    SCOPED_TRACE(declaration.substr(0, 48));
    PropertyRegistry registry;
    registry.parseStyle("mask-image: url(#ok)");
    registry.parseStyle(declaration);
    EXPECT_THAT(registry.maskImage.get(),
                Optional(testing::ElementsAre(MaskImageSource(Reference("#ok")))));
  }
}

TEST(PropertyRegistry, LongMaskListsKeepTheValuesThatLayersCanUse) {
  // Values past the last layer have no effect, so a long list must not make the property invalid.
  PropertyRegistry registry;
  registry.parseStyle("mask-composite: intersect, " + CommaList("subtract", 1000) +
                      "; mask-mode: " + CommaList("luminance", 1000));
  const auto composites = registry.maskComposite.get();
  ASSERT_THAT(composites, Optional(testing::SizeIs(kMaxRetainedMaskLayers)));
  EXPECT_THAT(composites->front(), Eq(MaskComposite::Intersect));
  EXPECT_THAT(composites->back(), Eq(MaskComposite::Subtract));
  EXPECT_THAT(registry.maskMode.get(), Optional(testing::Each(MaskMode::Luminance)));
}

TEST(PropertyRegistry, MaskPositionDefaultsAndNegativeNonNegativeRejection) {
  // Initial `mask-position` is `0% 0%` (both unset and when omitted in `mask` shorthand).
  const MaskPosition topLeft{
      RadialClipPath::Position{Lengthd(0.0, Lengthd::Unit::Percent), false},
      RadialClipPath::Position{Lengthd(0.0, Lengthd::Unit::Percent), false},
  };
  const MaskPosition centered = MaskPosition::Center();
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.maskPosition.get(), Optional(testing::ElementsAre(topLeft)));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask: url(#m)");
    EXPECT_THAT(registry.maskPosition.get(), Optional(testing::ElementsAre(topLeft)));
  }
  // Single-value `<position>` defaults the omitted axis to `50%`.
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-position: left, top, 10px");
    EXPECT_THAT(
        registry.maskPosition.get(),
        Optional(testing::ElementsAre(
            MaskPosition{RadialClipPath::Position{Lengthd(0.0, Lengthd::Unit::Percent), false},
                         RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false}},
            MaskPosition{RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false},
                         RadialClipPath::Position{Lengthd(0.0, Lengthd::Unit::Percent), false}},
            MaskPosition{RadialClipPath::Position{Lengthd(10.0, Lengthd::Unit::Px), false},
                         RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false}})));
  }
  // Radial-gradient centers default to `50% 50%`, and single-value `at left` keeps `y = 50%`.
  {
    PropertyRegistry registry;
    registry.parseStyle(
        "mask-image: radial-gradient(white, transparent), "
        "radial-gradient(at left, white, transparent)");
    const auto maskImages = registry.maskImage.get();
    ASSERT_THAT(maskImages, Optional(testing::SizeIs(2)));
    const auto* grad0 = std::get_if<CssRadialGradient>(&(*maskImages)[0].value);
    const auto* grad1 = std::get_if<CssRadialGradient>(&(*maskImages)[1].value);
    ASSERT_THAT(grad0, testing::NotNull());
    ASSERT_THAT(grad1, testing::NotNull());
    EXPECT_EQ(grad0->center, centered);
    EXPECT_EQ(
        grad1->center,
        (MaskPosition{RadialClipPath::Position{Lengthd(0.0, Lengthd::Unit::Percent), false},
                      RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false}}));
  }
  // Negative literal lengths/percentages are rejected in `mask-size`, `mask` shorthand size, and
  // radial-gradient explicit radii.
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-size: 32px 16px; mask-image: url(#ok)");
    for (const std::string_view decl : {
             "mask-size: -1px 32px",
             "mask-size: 32px -10%",
             "mask-size: -5px",
             "mask: url(#bad) 0 0 / -1px 32px",
             "mask-image: radial-gradient(circle -10px, white, transparent)",
             "mask-image: radial-gradient(ellipse -10px 20px, white, transparent)",
             "mask-image: radial-gradient(ellipse 10px -20%, white, transparent)",
             "mask-image: radial-gradient(circle 50%, white, transparent)",
             "mask-image: radial-gradient(circle calc(50% + 0px), white, transparent)",
             "mask-image: radial-gradient(calc(50% + 0px), white, transparent)",
         }) {
      SCOPED_TRACE(decl);
      const css::Declaration parsed = css::CSS::ParseStyleAttribute(decl).at(0);
      EXPECT_THAT(registry.parseProperty(parsed, Specificity::Override()),
                  testing::Ne(std::nullopt));
    }
    EXPECT_THAT(registry.maskSize.get(),
                Optional(testing::ElementsAre(MaskSize{MaskSize::Mode::Lengths,
                                                       Lengthd(32.0, Lengthd::Unit::Px),
                                                       Lengthd(16.0, Lengthd::Unit::Px)})));
    EXPECT_THAT(registry.maskImage.get(),
                Optional(testing::ElementsAre(MaskImageSource(Reference("#ok")))));

    // Pure-length calc() (without percentage) remains valid as an explicit circle radius.
    const css::Declaration validCircleCalc =
        css::CSS::ParseStyleAttribute(
            "mask-image: radial-gradient(circle calc(10px + 5px), white, transparent)")
            .at(0);
    EXPECT_THAT(registry.parseProperty(validCircleCalc, Specificity::Override()), Eq(std::nullopt));
  }

  // `no-clip` may appear either before or after the `<geometry-box>` in the `mask` shorthand,
  // while duplicate `no-clip` or extra geometry boxes remain rejected.
  {
    PropertyRegistry before;
    before.parseStyle("mask: url(#m) no-clip fill-box");
    EXPECT_THAT(before.maskOrigin.get(), Optional(testing::ElementsAre(MaskGeometryBox::FillBox)));
    EXPECT_THAT(before.maskClip.get(), Optional(testing::ElementsAre(MaskGeometryBox::NoClip)));

    PropertyRegistry after;
    after.parseStyle("mask: url(#m) fill-box no-clip");
    EXPECT_THAT(after.maskOrigin.get(), Optional(testing::ElementsAre(MaskGeometryBox::FillBox)));
    EXPECT_THAT(after.maskClip.get(), Optional(testing::ElementsAre(MaskGeometryBox::NoClip)));

    for (const std::string_view invalid : {
             "mask: url(#m) no-clip fill-box view-box",
             "mask: url(#m) fill-box view-box no-clip",
             "mask: url(#m) no-clip no-clip",
         }) {
      SCOPED_TRACE(invalid);
      PropertyRegistry reg;
      const css::Declaration decl = css::CSS::ParseStyleAttribute(invalid).at(0);
      EXPECT_THAT(reg.parseProperty(decl, Specificity::Override()), testing::Ne(std::nullopt));
    }
  }
}

TEST(PropertyRegistry, MarkerShorthandAcceptsNoneAndQuotedUrls) {
  PropertyRegistry quoted;
  quoted.parseStyle("marker: url(\"#m\")");
  EXPECT_THAT(quoted.markerStart.get(), Optional(Reference("#m")));
  EXPECT_THAT(quoted.markerMid.get(), Optional(Reference("#m")));
  EXPECT_THAT(quoted.markerEnd.get(), Optional(Reference("#m")));

  PropertyRegistry none;
  none.parseStyle("marker: url(#m); marker: none");
  for (const auto* property : {&none.markerStart, &none.markerMid, &none.markerEnd}) {
    EXPECT_THAT(property->state, Eq(PropertyState::Set));
    EXPECT_THAT(property->get(), Eq(std::nullopt));
  }

  PropertyRegistry trailing;
  trailing.parseStyle("marker: url(#m); marker: url(#n) junk");
  EXPECT_THAT(trailing.markerEnd.get(), Optional(Reference("#m")));
}

TEST(PropertyRegistry, PathClipStoresParsedGeometryAndChargesCapacity) {
  PropertyRegistry registry;
  registry.parseStyle("clip-path:path(evenodd, 'M-2 3Q4 5 6 7Z') fill-box");
  const ClipPath* clip = registry.clipPath.getStoredValue();
  ASSERT_THAT(clip, testing::NotNull());
  ASSERT_THAT(clip->value, testing::VariantWith<PathClipPath>(testing::_));
  const auto& path = std::get<PathClipPath>(clip->value);
  EXPECT_EQ(path.box, RadialClipPath::Box::Fill);
  EXPECT_EQ(clip->clipRule(), ClipRule::EvenOdd);
  EXPECT_THAT(path.data,
              Eq(PathBuilder().moveTo({-2, 3}).quadTo({4, 5}, {6, 7}).closePath().build()));
  const auto bytes = path.data.retainedBytes();
  ASSERT_THAT(bytes, Optional(testing::Gt(0u)));
  EXPECT_EQ(registry.complexPropertyBytes(), *bytes);
  const PropertyRegistry copy = registry;
  const auto* copiedClip = copy.clipPath.getStoredValue();
  ASSERT_THAT(copiedClip, testing::NotNull());
  ASSERT_THAT(copiedClip->value, testing::VariantWith<PathClipPath>(testing::_));
  const auto copiedBytes = std::get<PathClipPath>(copiedClip->value).data.retainedBytes();
  ASSERT_THAT(copiedBytes, Optional(testing::Gt(0u)));
  EXPECT_EQ(copy.complexPropertyBytes(), *copiedBytes);
}

// A repeated closepath changes the path, so it changes the key that decides whether two
// declarations are equal. The source text of both has the same length.
TEST(PropertyRegistry, PathClipDeclarationKeySeesRepeatedClosePath) {
  const auto parse = [](std::string_view data) {
    PropertyRegistry registry;
    registry.parseStyle("clip-path:path('" + std::string(data) + "')");
    return registry;
  };
  const PropertyRegistry once = parse("M0 0H9V9Z ");
  const PropertyRegistry twice = parse("M0 0H9V9ZZ");

  ASSERT_THAT(once.localDeclarationKey(), Optional(testing::_));
  EXPECT_THAT(parse("M0 0H9V9Z ").localDeclarationKey(), Eq(once.localDeclarationKey()));
  EXPECT_THAT(twice.localDeclarationKey(), testing::Ne(once.localDeclarationKey()));
  EXPECT_FALSE(twice.exactlyEquals(once));
}

TEST(PropertyRegistry, PathClipDecodedByteLimitAndEscapes) {
  PropertyRegistry escaped;
  escaped.parseStyle(R"css(clip-path:path('\4d 0 0H10V10Z'))css");
  EXPECT_THAT(
      escaped.clipPath.get(),
      Optional(testing::Field(&ClipPath::value, testing::VariantWith<PathClipPath>(testing::_))));
  const std::string data = "M0 0" + std::string(PathClipPath::kMaximumDataBytes - 4, ' ');
  PropertyRegistry atLimit;
  atLimit.parseStyle("clip-path:path('" + data + "')");
  EXPECT_THAT(
      atLimit.clipPath.get(),
      Optional(testing::Field(&ClipPath::value, testing::VariantWith<PathClipPath>(testing::_))));
  PropertyRegistry tooLarge;
  tooLarge.parseStyle("clip-path:url(#clip);clip-path:path('" + data + " ')");
  EXPECT_THAT(tooLarge.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
}

TEST(PropertyRegistry, PathClipAcceptsQuotedDataAndFillRule) {
  for (const auto value : {"path(\"M8 8H32V32H8Z\")", "path(evenodd, 'M8 8H32V32H8Z') fill-box",
                           "view-box PATH(nonzero, \"M8 8L32 32\")", "path('M8 8')"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:" + std::string(value));
    EXPECT_THAT(registry.clipPath.get(), Optional(testing::_));
  }
}

TEST(PropertyRegistry, InvalidPathClipKeepsEarlierDeclaration) {
  for (const auto value :
       {"path()", "path('')", "path(' ')", "path(M0 0)", "path(evenodd 'M0 0')", "path(, 'M0 0')",
        "path(unknown, 'M0 0')", "path('M0 0', 'M1 1')", "path('M0 0L')",
        "path('M0 0L1 1 garbage')", "path('M0 0') fill-box view-box"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:" + std::string(value));
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
}

TEST(PropertyRegistry, RoundedInsetAcceptsOneToFourRadiiAndIndependentAxes) {
  for (const auto value : {"8px round 4px", "8px round 4px 8px", "8px round 4px 8px 12px",
                           "8px round 4px 8px 12px 16px", "8px round 20% / .5em",
                           "1px 2px 3px 4px round 1px 2px 3px 4px / 4px 3px 2px 1px"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:inset(" + std::string(value) + ") fill-box");
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<InsetClipPath>(testing::_))));
    EXPECT_EQ(registry.complexPropertyBytes(), 0u);
  }
}

TEST(PropertyRegistry, InsetAcceptsAndDecorationRejectsEveryViewportUnit) {
  constexpr std::string_view kViewportUnits[] = {
      "vw",  "vh",  "vmin", "vmax", "vi",    "vb",    "svw", "svh", "svi", "svb", "svmin", "svmax",
      "lvw", "lvh", "lvi",  "lvb",  "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
  };
  for (const std::string_view unit : kViewportUnits) {
    SCOPED_TRACE(unit);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#fallback);clip-path:inset(1" + std::string(unit) +
                        ");text-decoration-thickness:3px;text-decoration-thickness:1" +
                        std::string(unit));
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<InsetClipPath>(testing::_))));
    EXPECT_THAT(
        registry.textDecorationThickness.get(),
        Optional(testing::AllOf(
            testing::Field(&TextDecorationThickness::kind, TextDecorationThickness::Kind::Length),
            testing::Field(&TextDecorationThickness::value, LengthValueIs(3, Lengthd::Unit::Px)))));

    PropertyRegistry mathRegistry;
    mathRegistry.parseStyle("clip-path:url(#fallback);clip-path:inset(calc(1" + std::string(unit) +
                            " + 1px));text-decoration-thickness:3px;"
                            "text-decoration-thickness:calc(1" +
                            std::string(unit) + " + 1px)");
    EXPECT_THAT(mathRegistry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<InsetClipPath>(testing::_))));
    EXPECT_THAT(
        mathRegistry.textDecorationThickness.get(),
        Optional(testing::AllOf(
            testing::Field(&TextDecorationThickness::kind, TextDecorationThickness::Kind::Length),
            testing::Field(&TextDecorationThickness::value, LengthValueIs(3, Lengthd::Unit::Px)))));
  }
}

TEST(PropertyRegistry, RoundedInsetExpandsIndependentCornerPairs) {
  struct Example {
    std::string_view value;
    std::array<double, 4> x;
    std::array<double, 4> y;
  };
  for (const auto& example :
       {Example{"1px", {1, 1, 1, 1}, {1, 1, 1, 1}}, Example{"1px 2px", {1, 2, 1, 2}, {1, 2, 1, 2}},
        Example{"1px 2px 3px", {1, 2, 3, 2}, {1, 2, 3, 2}},
        Example{"1px 2px 3px 4px / 4px 3px 2px 1px", {1, 2, 3, 4}, {4, 3, 2, 1}}}) {
    SCOPED_TRACE(example.value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:inset(0 round " + std::string(example.value) + ")");
    const auto clip = registry.clipPath.get();
    ASSERT_THAT(clip, Optional(testing::Field(&ClipPath::value,
                                              testing::VariantWith<InsetClipPath>(testing::_))));
    const auto& inset = std::get<InsetClipPath>(clip->value);
    EXPECT_THAT(inset.radiiX, testing::ElementsAre(LengthValueIs(example.x[0], Lengthd::Unit::Px),
                                                   LengthValueIs(example.x[1], Lengthd::Unit::Px),
                                                   LengthValueIs(example.x[2], Lengthd::Unit::Px),
                                                   LengthValueIs(example.x[3], Lengthd::Unit::Px)));
    EXPECT_THAT(inset.radiiY, testing::ElementsAre(LengthValueIs(example.y[0], Lengthd::Unit::Px),
                                                   LengthValueIs(example.y[1], Lengthd::Unit::Px),
                                                   LengthValueIs(example.y[2], Lengthd::Unit::Px),
                                                   LengthValueIs(example.y[3], Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, RoundedInsetComputesLengthsButRetainsPercentages) {
  PropertyRegistry registry;
  registry.parseStyle("font-size:20px;clip-path:inset(0 round .2em 1rem / 25%)");
  registry.resolveInsetClipLengths(30);
  const auto clip = registry.clipPath.get();
  ASSERT_THAT(clip, Optional(testing::Field(&ClipPath::value,
                                            testing::VariantWith<InsetClipPath>(testing::_))));
  const auto& inset = std::get<InsetClipPath>(clip->value);
  EXPECT_THAT(inset.radiiX, testing::ElementsAre(LengthValueIs(4, Lengthd::Unit::Px),
                                                 LengthValueIs(30, Lengthd::Unit::Px),
                                                 LengthValueIs(4, Lengthd::Unit::Px),
                                                 LengthValueIs(30, Lengthd::Unit::Px)));
  EXPECT_THAT(inset.radiiY, testing::Each(LengthValueIs(25, Lengthd::Unit::Percent)));
  EXPECT_EQ(registry.complexPropertyBytes(), 0u);
  RecordProperty("ClipPathBytes", sizeof(ClipPath));
  RecordProperty("PropertyRegistryBytes", sizeof(PropertyRegistry));
}

TEST(PropertyRegistry, RoundedInsetRejectsMalformedRadiusAtomically) {
  for (const auto radius :
       {"", "-1px", "1px -1%", "1px / -1px", "1px /", "/ 1px", "1px / 2px / 3px",
        "1px 2px 3px 4px 5px", "-1e999px", "1unknown", "calc()", "calc(1px + 2deg)"}) {
    SCOPED_TRACE(radius);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:inset(0 round " + std::string(radius) +
                        ")");
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
  for (const auto radius :
       {"1ex", "1ch", "1vw", "1vh", "1vmin", "1vmax", "1e999px", "calc(1px + 2px)"}) {
    SCOPED_TRACE(radius);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:inset(0 round " + std::string(radius) + ")");
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<InsetClipPath>(testing::_))));
  }
}

TEST(PropertyRegistry, RoundedInsetPresentationAcceptsUserUnits) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.parsePresentationAttribute("clip-path", "inset(2 round 4 / 8)"),
              NoParseError());
  EXPECT_THAT(
      registry.clipPath.get(),
      Optional(testing::Field(&ClipPath::value, testing::VariantWith<InsetClipPath>(testing::_))));
}

TEST(PropertyRegistry, InsetOffsetsExpandAndRetainInlineStorage) {
  struct Example {
    std::string_view value;
    std::array<double, 4> offsets;
  };
  for (const auto& example :
       {Example{"1px", {1, 1, 1, 1}}, Example{"1px 2px", {1, 2, 1, 2}},
        Example{"1px 2px 3px", {1, 2, 3, 2}}, Example{"1px 2px 3px 4px", {1, 2, 3, 4}}}) {
    SCOPED_TRACE(example.value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:fill-box inset(" + std::string(example.value) + ")");
    const auto clip = registry.clipPath.get();
    ASSERT_THAT(clip, Optional(testing::Field(&ClipPath::value,
                                              testing::VariantWith<InsetClipPath>(testing::_))));
    const auto& inset = std::get<InsetClipPath>(clip->value);
    EXPECT_EQ(inset.box, RadialClipPath::Box::Fill);
    for (std::size_t i = 0; i < example.offsets.size(); ++i) {
      EXPECT_THAT(inset.offsets[i], LengthValueIs(example.offsets[i], Lengthd::Unit::Px));
    }
    EXPECT_EQ(registry.complexPropertyBytes(), 0u);
  }
}

TEST(PropertyRegistry, InsetAcceptsNegativePercentagesAndPresentationUnits) {
  PropertyRegistry registry;
  registry.parseStyle("clip-path:INSET(-10% 2px) view-box");
  const auto clip = registry.clipPath.get();
  ASSERT_THAT(clip, Optional(testing::Field(&ClipPath::value,
                                            testing::VariantWith<InsetClipPath>(testing::_))));
  const auto& inset = std::get<InsetClipPath>(clip->value);
  EXPECT_THAT(inset.offsets[0], LengthValueIs(-10, Lengthd::Unit::Percent));
  EXPECT_THAT(inset.offsets[2], LengthValueIs(-10, Lengthd::Unit::Percent));
  EXPECT_EQ(inset.box, RadialClipPath::Box::View);
  PropertyRegistry presentation;
  EXPECT_THAT(presentation.parsePresentationAttribute("clip-path", "inset(1 2 3 4)"),
              NoParseError());
  const auto presentationClip = presentation.clipPath.get();
  ASSERT_THAT(
      presentationClip,
      Optional(testing::Field(&ClipPath::value, testing::VariantWith<InsetClipPath>(testing::_))));
  EXPECT_THAT(std::get<InsetClipPath>(presentationClip->value).offsets[3],
              LengthValueIs(4, Lengthd::Unit::None));
  EXPECT_EQ(testing::PrintToString(*clip), "inset(-10% 2px -10% 2px) view-box");
}

TEST(PropertyRegistry, InsetAcceptsContextualUnitsAndMath) {
  for (const auto unit : {"ex", "ch", "cap", "ic", "lh", "vw", "vh", "vmin", "vmax"}) {
    SCOPED_TRACE(unit);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:inset(1px 1" + std::string(unit) + ")");
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<InsetClipPath>(testing::_))));
  }
}

TEST(PropertyRegistry, InsetAbsoluteLengthsComputeAndOverflowRemainsClipped) {
  PropertyRegistry registry;
  registry.parseStyle("clip-path:inset(1in 72pt 2.54cm 25%)");
  registry.resolveInsetClipLengths(30);
  EXPECT_THAT(registry.clipPath.get(),
              Optional(testing::Field(
                  &ClipPath::value,
                  testing::VariantWith<InsetClipPath>(testing::Field(
                      &InsetClipPath::offsets,
                      testing::ElementsAre(LengthValueIs(96, Lengthd::Unit::Px),
                                           LengthValueIs(96, Lengthd::Unit::Px),
                                           LengthValueIs(96, Lengthd::Unit::Px),
                                           LengthValueIs(25, Lengthd::Unit::Percent)))))));
  registry.parseStyle("clip-path:inset(1e308em)");
  registry.resolveInsetClipLengths(30);
  EXPECT_THAT(
      registry.clipPath.get(),
      Optional(testing::Field(&ClipPath::value,
                              testing::VariantWith<InsetClipPath>(testing::Field(
                                  &InsetClipPath::offsets,
                                  testing::Each(LengthValueIs(50, Lengthd::Unit::Percent)))))));
}

TEST(PropertyRegistry, InvalidInsetKeepsEarlierDeclaration) {
  for (const std::string_view value :
       {"inset()", "inset(1px 2px 3px 4px 5px)", "inset(1px, 2px)", "inset(2)", "inset(auto)",
        "inset(1px round)", "inset(round 2px)", "inset(calc())", "inset(calc(2px + 3deg))",
        "inset(1px) fill-box view-box", "inset(1px) garbage"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:" + std::string(value));
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
}

TEST(PropertyRegistry, PolygonRetainedCapacityIsCharged) {
  PolygonClipPath polygon;
  polygon.vertices.reserve(8);
  polygon.vertices.push_back({Lengthd(0), Lengthd(0)});
  const std::size_t expected = polygon.vertices.capacity() * sizeof(PolygonClipPath::Vertex);
  PropertyRegistry registry;
  registry.clipPath.set(ClipPath(std::move(polygon)), Specificity());
  EXPECT_EQ(registry.complexPropertyBytes(), expected);
}

TEST(PropertyRegistry, PolygonClipParsesRuleCoordinatesAndBox) {
  PropertyRegistry registry;
  registry.parseStyle("clip-path:polygon(evenodd, -2px 0, 50% 100%, 0 5px) fill-box");
  const auto clip = registry.clipPath.get();
  ASSERT_THAT(clip, Optional(testing::Field("value", &ClipPath::value,
                                            testing::VariantWith<PolygonClipPath>(testing::_))));
  const auto& polygon = std::get<PolygonClipPath>(clip->value);
  EXPECT_EQ(polygon.rule, ClipRule::EvenOdd);
  EXPECT_EQ(polygon.box, RadialClipPath::Box::Fill);
  ASSERT_EQ(polygon.vertices.size(), 3u);
  EXPECT_THAT(polygon.vertices[0].x, Eq(Lengthd(-2, Lengthd::Unit::Px)));
  EXPECT_THAT(polygon.vertices[1].x, Eq(Lengthd(50, Lengthd::Unit::Percent)));
  EXPECT_THAT(polygon.vertices[1].y, Eq(Lengthd(100, Lengthd::Unit::Percent)));

  PropertyRegistry presentation;
  EXPECT_THAT(presentation.parsePresentationAttribute("clip-path", "polygon(2 3, 4 5)"),
              NoParseError());
  ASSERT_THAT(
      presentation.clipPath.get(),
      Optional(testing::Field("value", &ClipPath::value,
                              testing::VariantWith<PolygonClipPath>(testing::Field(
                                  "vertices", &PolygonClipPath::vertices, testing::SizeIs(2))))));
}

TEST(PropertyRegistry, InvalidPolygonKeepsEarlierDeclaration) {
  for (const std::string_view value :
       {"polygon()", "polygon(evenodd)", "polygon(evenodd 0 0)", "polygon(0)", "polygon(0 0,)",
        "polygon(0 0 0 0)", "polygon(0 0,,0 0)", "polygon(2 3, 4 5)",
        "polygon(0 0) fill-box view-box", "polygon(0 0, 0 calc(2px + 1deg))",
        "polygon(round 1px, 0 0, 1px 0, 0 1px)"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:" + std::string(value));
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
}

TEST(PropertyRegistry, PolygonVertexLimitIsBounded) {
  auto declaration = css::CSS::ParseStyleAttribute("clip-path:polygon(0 0,0 0)").front();
  auto& function = declaration.values.front().get<css::Function>();
  const auto coordinate = function.values[0];
  const auto comma = function.values[3];
  function.values.clear();
  for (std::size_t i = 0; i < PolygonClipPath::kMaximumVertices; ++i) {
    if (i) {
      function.values.push_back(comma);
    }
    function.values.push_back(coordinate);
    function.values.push_back(coordinate);
  }
  auto result = ParseBasicShapeClipPath(declaration.values, false);
  ASSERT_THAT(result, ParseResultIs(testing::Field(
                          "value", &ClipPath::value,
                          testing::VariantWith<PolygonClipPath>(testing::Field(
                              "vertices", &PolygonClipPath::vertices,
                              testing::SizeIs(PolygonClipPath::kMaximumVertices))))));
  function.values.push_back(comma);
  function.values.push_back(coordinate);
  function.values.push_back(coordinate);
  EXPECT_THAT(ParseBasicShapeClipPath(declaration.values, false), ParseErrorIs(testing::_));
}

TEST(PropertyRegistry, EllipseClipParsingAndInvalidDeclarationFallback) {
  PropertyRegistry valid;
  valid.parseStyle("clip-path:ellipse(8px 4px at right 2px bottom 3px) fill-box");
  EllipseClipPath expected;
  expected.box = RadialClipPath::Box::Fill;
  expected.radiusXType = RadialClipPath::Radius::Length;
  expected.radiusYType = RadialClipPath::Radius::Length;
  expected.radiusX = Lengthd(8, Lengthd::Unit::Px);
  expected.radiusY = Lengthd(4, Lengthd::Unit::Px);
  expected.x = {Lengthd(2, Lengthd::Unit::Px), true};
  expected.y = {Lengthd(3, Lengthd::Unit::Px), true};
  EXPECT_THAT(valid.clipPath.get(), Optional(ClipPath(expected)));

  PropertyRegistry presentation;
  EXPECT_THAT(presentation.parsePresentationAttribute("clip-path", "ellipse(8 4)"), NoParseError());
  expected.box = RadialClipPath::Box::Stroke;
  expected.radiusX = Lengthd(8);
  expected.radiusY = Lengthd(4);
  expected.x = {};
  expected.y = {};
  EXPECT_THAT(presentation.clipPath.get(), Optional(ClipPath(expected)));
  for (const std::string_view invalid :
       {"ellipse(4px)", "ellipse(-1px 2px)", "ellipse(1px -2px)", "ellipse(1px 2px 3px)",
        "ellipse(1px 2px at)", "ellipse(1px 2px at left right)", "ellipse(1px 2px) garbage",
        "ellipse(1px 2px) fill-box stroke-box", "ellipse(4 8)"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:" + std::string(invalid));
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
}

TEST(PropertyRegistry, CircleClipStyleAndPresentationGrammarStayDistinct) {
  PropertyRegistry registry;
  registry.parseStyle("clip-path:url(#clip);clip-path:circle(4)");
  EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  PropertyRegistry presentation;
  EXPECT_THAT(presentation.parsePresentationAttribute("clip-path", "circle(4)"), NoParseError());
  CircleClipPath expected;
  expected.radiusType = CircleClipPath::Radius::Length;
  expected.radius = Lengthd(4);
  EXPECT_THAT(presentation.clipPath.get(), Optional(ClipPath(expected)));
}

TEST(PropertyRegistry, InvalidClipDeclarationsPreserveTheEarlierValue) {
  for (const std::string_view invalid :
       {"none garbage", "url(#other) garbage", "circle(4px at)", "circle(-1px)",
        "circle(2px at left right)", "circle(2px) fill-box stroke-box"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("clip-path:url(#clip);clip-path:" + std::string(invalid));
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }
}

TEST(PropertyRegistry, PaintReferenceTransformOriginAndFilterFunctionEdges) {
  {
    PropertyRegistry registry;
    registry.parseStyle("fill: url(#paint)");
    ASSERT_TRUE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(),
                Optional(PaintServer(PaintServer::ElementReference("#paint"))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: url(#paint) none");
    ASSERT_TRUE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(),
                Optional(PaintServer(PaintServer::ElementReference::WithNoneFallback("#paint"))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("fill: url(#paint) red");
    ASSERT_TRUE(registry.fill.isSpecified());
    EXPECT_THAT(registry.fill.get(), Optional(PaintServer(PaintServer::ElementReference(
                                         "#paint", Color(RGBA(0xFF, 0x00, 0x00, 0xFF))))));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("fill: context-fill red").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected tokens after paint server value"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("fill: url(#paint) bogus").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid paint server url, failed to parse fallback"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("clip-path: url(#clip)");
    ASSERT_TRUE(registry.clipPath.isSpecified());
    EXPECT_THAT(registry.clipPath.get(), Optional(ClipPath(Reference("#clip"))));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("clip-path: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid basic shape clip-path"));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("clip-path", ""),
                ParseErrorIs("Empty clip-path value"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("transform-origin: invalid top").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid length or percentage"));
  }

  {
    // After #514, single-keyword transform-origin is valid. "left,top" parses
    // "left" as a valid single keyword; the comma is a declaration separator
    // and "top" is a separate (ignored) token. This is correct per CSS spec.
    PropertyRegistry registry;
    registry.parseStyle("transform-origin: left,top");
    ASSERT_TRUE(registry.transformOrigin.isSpecified());
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("transform-origin: left invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid length or percentage"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("transform-origin: left top 1px").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected token in transform-origin"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: blur()");
    const auto& blur = (*registry.filter.getStoredValue()).front().get<FilterEffect::Blur>();
    EXPECT_EQ(blur.stdDeviationX, Lengthd(0, Lengthd::Unit::Px));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: blur( )");
    const auto& blur = (*registry.filter.getStoredValue()).front().get<FilterEffect::Blur>();
    EXPECT_EQ(blur.stdDeviationX, Lengthd(0, Lengthd::Unit::Px));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: blur(0)");
    const auto& blur = (*registry.filter.getStoredValue()).front().get<FilterEffect::Blur>();
    EXPECT_EQ(blur.stdDeviationX, Lengthd(0, Lengthd::Unit::Px));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate()");
    EXPECT_DOUBLE_EQ(
        (*registry.filter.getStoredValue()).front().get<FilterEffect::HueRotate>().angleDegrees,
        0.0);
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate( )");
    EXPECT_DOUBLE_EQ(
        (*registry.filter.getStoredValue()).front().get<FilterEffect::HueRotate>().angleDegrees,
        0.0);
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate(45deg)");
    EXPECT_DOUBLE_EQ(
        (*registry.filter.getStoredValue()).front().get<FilterEffect::HueRotate>().angleDegrees,
        45.0);
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: hue-rotate(1px)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid angle unit for hue-rotate"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: hue-rotate(invalid)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid hue-rotate value"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: brightness( )");
    EXPECT_DOUBLE_EQ(
        (*registry.filter.getStoredValue()).front().get<FilterEffect::Brightness>().amount, 1.0);
  }

  {
    const char* invalidFilters[] = {
        "brightness(invalid)", "contrast(invalid)", "grayscale(invalid)", "invert(invalid)",
        "opacity(invalid)",    "saturate(invalid)", "sepia(invalid)"};

    for (const char* filter : invalidFilters) {
      PropertyRegistry registry;
      css::Declaration declaration =
          css::CSS::ParseStyleAttribute(std::string("filter: ") + filter).at(0);
      EXPECT_TRUE(registry.parseProperty(declaration, Specificity()).has_value());
    }
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("filter", "drop-shadow(1 2)"),
                ParseResultIs(true));
    const auto& shadow =
        (*registry.filter.getStoredValue()).front().get<FilterEffect::DropShadow>();
    EXPECT_EQ(shadow.offsetX, Lengthd(1, Lengthd::Unit::None));
    EXPECT_EQ(shadow.offsetY, Lengthd(2, Lengthd::Unit::None));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(red foo)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Expected offset-x for drop-shadow"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(1px foo)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Expected offset-y for drop-shadow"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: unknown(1)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unknown filter function 'unknown'"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: blur(1foo)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid unit on blur length"));
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("filter", ""),
                ParseErrorIs("Invalid filter value"));
    EXPECT_THAT(registry.parsePresentationAttribute("filter", " "),
                ParseErrorIs("Invalid filter value"));
    EXPECT_THAT(registry.parsePresentationAttribute("filter", ","),
                ParseErrorIs("Invalid filter value"));
    EXPECT_THAT(registry.parsePresentationAttribute("filter", "/"),
                ParseErrorIs("Invalid filter value"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: url(#a) url(#b)");
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(FilterReferenceIs("#a"), FilterReferenceIs("#b")));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: url(#a) ");
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::ElementsAre(FilterReferenceIs("#a")));
  }
}

TEST(PropertyRegistry, VerticalAlignSetsBothLonghands) {
  struct TestCase {
    std::string_view value;
    DominantBaseline alignment;
    BaselineShift shift;
  };
  const BaselineShift kNoShift;
  const auto length = [](double value, Lengthd::Unit unit) {
    return BaselineShift(Lengthd(value, unit));
  };
  for (const auto& [value, alignment, shift] : std::initializer_list<TestCase>{
           {"baseline", DominantBaseline::Auto, kNoShift},
           {"text-bottom", DominantBaseline::TextBottom, kNoShift},
           {"alphabetic", DominantBaseline::Alphabetic, kNoShift},
           {"ideographic", DominantBaseline::Ideographic, kNoShift},
           {"middle", DominantBaseline::Middle, kNoShift},
           {"central", DominantBaseline::Central, kNoShift},
           {"mathematical", DominantBaseline::Mathematical, kNoShift},
           {"text-top", DominantBaseline::TextTop, kNoShift},
           {"sub", DominantBaseline::Auto, BaselineShift::Sub()},
           {"super", DominantBaseline::Auto, BaselineShift::Super()},
           {"top", DominantBaseline::Auto, BaselineShift::Top()},
           {"center", DominantBaseline::Auto, BaselineShift::Center()},
           {"bottom", DominantBaseline::Auto, BaselineShift::Bottom()},
           {"-3px", DominantBaseline::Auto, length(-3, Lengthd::Unit::Px)},
           {"25%", DominantBaseline::Auto, length(0.25, Lengthd::Unit::Em)},
           {"40%", DominantBaseline::Auto, length(0.4, Lengthd::Unit::Em)},
           {"0.4em", DominantBaseline::Auto, length(0.4, Lengthd::Unit::Em)},
           {"0", DominantBaseline::Auto, kNoShift},
           {"calc(1px + 2px)", DominantBaseline::Auto, length(3, Lengthd::Unit::Px)},
           {"first", DominantBaseline::Auto, kNoShift},
           {"last", DominantBaseline::Auto, kNoShift},
           {"middle super", DominantBaseline::Middle, BaselineShift::Super()},
           {"2px text-top", DominantBaseline::TextTop, length(2, Lengthd::Unit::Px)},
           {"SUPER Last Middle", DominantBaseline::Middle, BaselineShift::Super()},
           {"middle top", DominantBaseline::Middle, BaselineShift::Top()},
           {"first bottom", DominantBaseline::Auto, BaselineShift::Bottom()},
           {"Center text-top LAST", DominantBaseline::TextTop, BaselineShift::Center()},
       }) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("alignment-baseline: hanging; baseline-shift: 9px");
    registry.parseStyle("vertical-align: " + std::string(value));
    EXPECT_THAT(registry.alignmentBaseline.get(), Optional(alignment));
    EXPECT_THAT(registry.baselineShift.get(), Optional(shift));
    EXPECT_THAT(SpecifiedProperties(registry),
                testing::UnorderedElementsAre("alignment-baseline", "baseline-shift"));
  }
}

// Legacy SVG keywords belong to the longhands only. A value with an invalid part must not set the
// valid part.
TEST(PropertyRegistry, VerticalAlignDropsInvalidDeclarationsWhole) {
  for (const std::string_view value : {"text-before-edge",
                                       "text-after-edge",
                                       "before-edge",
                                       "after-edge",
                                       "hanging",
                                       "auto",
                                       "first last",
                                       "last last",
                                       "middle central",
                                       "baseline baseline",
                                       "sub super",
                                       "2px 3px",
                                       "super 2px",
                                       "top bottom",
                                       "center center",
                                       "top super",
                                       "2px bottom",
                                       "top middle central",
                                       "5",
                                       "middle 5",
                                       "2deg",
                                       "super, middle",
                                       "super inherit",
                                       "middle unknown"}) {
    SCOPED_TRACE(value);
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("vertical-align: " + std::string(value)).at(0);
    EXPECT_FALSE(PropertyRegistry::supportsDeclaration(declaration));

    PropertyRegistry registry;
    registry.parseStyle("alignment-baseline: central; baseline-shift: 9px");
    EXPECT_THAT(registry.parseProperty(declaration, Specificity::Override()),
                Optional(testing::Field("reason", &ParseDiagnostic::reason,
                                        Eq(RcString("Invalid vertical-align value")))));
    EXPECT_THAT(registry.alignmentBaseline.get(), Optional(DominantBaseline::Central));
    EXPECT_THAT(registry.baselineShift.get(),
                Optional(BaselineShift(Lengthd(9, Lengthd::Unit::Px))));
  }

  PropertyRegistry empty;
  EXPECT_THAT(empty.parseProperty(css::Declaration(RcString("vertical-align")), Specificity()),
              testing::Ne(std::nullopt));
  EXPECT_THAT(SpecifiedProperties(empty), testing::IsEmpty());
}

TEST(PropertyRegistry, VerticalAlignCascadesPerLonghand) {
  struct TestCase {
    std::string_view style;
    DominantBaseline alignment;
    BaselineShift shift;
  };
  const BaselineShift kTwoPx(Lengthd(2, Lengthd::Unit::Px));
  const BaselineShift kSuper = BaselineShift::Super();
  for (const auto& [style, alignment, shift] : std::initializer_list<TestCase>{
           {"vertical-align: middle super; baseline-shift: 2px", DominantBaseline::Middle, kTwoPx},
           {"alignment-baseline: middle; baseline-shift: 2px; vertical-align: super",
            DominantBaseline::Auto, kSuper},
           {"baseline-shift: 2px !important; vertical-align: middle super",
            DominantBaseline::Middle, kTwoPx},
           {"vertical-align: middle super !important; alignment-baseline: central; "
            "baseline-shift: 2px",
            DominantBaseline::Middle, kSuper},
           {"vertical-align: middle super !important; vertical-align: 2px",
            DominantBaseline::Middle, kSuper},
       }) {
    SCOPED_TRACE(style);
    PropertyRegistry registry;
    registry.parseStyle(style);
    EXPECT_THAT(registry.alignmentBaseline.get(), Optional(alignment));
    EXPECT_THAT(registry.baselineShift.get(), Optional(shift));
  }
}

TEST(PropertyRegistry, VerticalAlignCssWideKeywordsApplyToBothLonghands) {
  PropertyRegistry parent;
  parent.parseStyle("vertical-align: middle super");
  for (const std::string_view value : {"inherit", "initial", "unset"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("vertical-align: central 2px; vertical-align: " + std::string(value));
    const PropertyRegistry computed = registry.inheritFrom(parent);
    const bool inherits = value == "inherit";
    EXPECT_THAT(computed.alignmentBaseline.get(),
                Optional(inherits ? DominantBaseline::Middle : DominantBaseline::Auto));
    EXPECT_THAT(computed.baselineShift.get(),
                Optional(inherits ? BaselineShift::Super() : BaselineShift()));
  }

  PropertyRegistry lineAlignedParent;
  lineAlignedParent.parseStyle("vertical-align: middle top");
  PropertyRegistry lineAlignedChild;
  lineAlignedChild.parseStyle("vertical-align: inherit");
  const PropertyRegistry inheritedTop = lineAlignedChild.inheritFrom(lineAlignedParent);
  EXPECT_THAT(inheritedTop.alignmentBaseline.get(), Optional(DominantBaseline::Middle));
  EXPECT_THAT(inheritedTop.baselineShift.get(), Optional(BaselineShift::Top()));

  const PropertyRegistry undeclared = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(undeclared.alignmentBaseline.get(), Optional(DominantBaseline::Auto));
  EXPECT_THAT(undeclared.baselineShift.get(), Optional(BaselineShift()));
}

// SVG 2 lists both longhands as presentation attributes, but not the shorthand.
TEST(PropertyRegistry, VerticalAlignIsNotAPresentationAttribute) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.parsePresentationAttribute("vertical-align", "super"), ParseResultIs(false));
  EXPECT_EQ(registry.numPropertiesSet(), 0);
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("vertical-align"));
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("vertical-align")));
}

TEST(PropertyRegistry, BaselineShiftSpacingAndDasharray) {
  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: baseline");
    EXPECT_THAT(registry.baselineShift.get(),
                Optional(BaselineShift(Lengthd(0, Lengthd::Unit::None))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: sub");
    EXPECT_THAT(registry.baselineShift.get(), Optional(BaselineShift::Sub()));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: super");
    EXPECT_THAT(registry.baselineShift.get(), Optional(BaselineShift::Super()));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: 50%");
    EXPECT_THAT(registry.baselineShift.get(),
                Optional(BaselineShift(Lengthd(0.5, Lengthd::Unit::Em))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("letter-spacing: normal; word-spacing: 2px");
    EXPECT_THAT(registry.letterSpacing.get(), Optional(Lengthd(0, Lengthd::Unit::None)));
    EXPECT_THAT(registry.wordSpacing.get(), Optional(Lengthd(2, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: 1 2, 3%");
    ASSERT_TRUE(registry.strokeDasharray.isSpecified());
    const auto& dasharray = (*registry.strokeDasharray.getStoredValue());
    EXPECT_THAT(dasharray, StrokeDasharrayIs(std::vector<Lengthd>{
                               Lengthd(1, Lengthd::Unit::None), Lengthd(2, Lengthd::Unit::None),
                               Lengthd(3, Lengthd::Unit::Percent)}));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: none");
    EXPECT_THAT(registry.strokeDasharray.get(), Optional(testing::IsEmpty()));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("stroke-dasharray: 1px foo").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected token in dasharray"));
  }
}

TEST(PropertyRegistry, CascadePriorityImportantInlineClearsWithoutClearingExplicitOverrides) {
  PropertyRegistry registry;
  registry.parseStyle("fill: red !important; opacity: 0.25 !important; x: 2px !important");
  EXPECT_TRUE(registry.fill.isSpecified());
  EXPECT_TRUE(registry.opacity.isSpecified());
  registry.clearStyleAttributeProperties();
  EXPECT_FALSE(registry.fill.isSpecified());
  EXPECT_FALSE(registry.opacity.isSpecified());
  EXPECT_TRUE(registry.unparsedProperties.empty());

  const PaintServer explicitFill(PaintServer::Solid(Color(RGBA(0, 0, 255, 255))));
  registry.fill.set(explicitFill, Specificity::Override());
  registry.parseStyle("fill: red !important");
  registry.clearStyleAttributeProperties();
  EXPECT_THAT(registry.fill.get(), Optional(explicitFill));
  EXPECT_EQ(registry.fill.specificity, Specificity::Override());
}

TEST(PropertyRegistry, CascadePriorityImportantResourceColorsUseSelectorRankInBothOrders) {
  for (const std::string_view property : {"stop-color", "flood-color"}) {
    const auto high =
        css::CSS::ParseStyleAttribute(std::string(property) + ": red !important").front();
    const auto low =
        css::CSS::ParseStyleAttribute(std::string(property) + ": blue !important").front();
    for (const bool highFirst : {false, true}) {
      SCOPED_TRACE(std::string(property) + (highFirst ? " high-first" : " low-first"));
      PropertyRegistry registry;
      if (highFirst) {
        EXPECT_EQ(registry.parseProperty(high, Specificity::FromABC(1, 0, 0)), std::nullopt);
      }
      EXPECT_EQ(registry.parseProperty(low, Specificity::FromABC(0, 0, 1)), std::nullopt);
      if (!highFirst) {
        EXPECT_EQ(registry.parseProperty(high, Specificity::FromABC(1, 0, 0)), std::nullopt);
      }
      const auto& color = property == "stop-color" ? registry.stopColor : registry.floodColor;
      EXPECT_THAT(color.get(), Optional(Color(RGBA(255, 0, 0, 255))));
    }
  }
}

TEST(PropertyRegistry, ResourceColorStyleParsingExposesTypedValues) {
  PropertyRegistry registry;
  registry.parseStyle("flood-color: red; stop-color: lime; lighting-color: blue");
  EXPECT_THAT(registry.floodColor.get(), Optional(Color(RGBA(255, 0, 0, 255))));
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 255, 0, 255))));
  EXPECT_THAT(registry.lightingColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
}

TEST(PropertyRegistry, LightingColorPreservesOriginsAndExplicitInheritance) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.lightingColor.get(), Optional(Color(RGBA(255, 255, 255, 255))));
  EXPECT_THAT(registry.parsePresentationAttribute("lighting-color", "red"), ParseResultIs(true));
  registry.parseStyle("lighting-color: blue !important");
  EXPECT_THAT(registry.parsePresentationAttribute("lighting-color", "lime"), ParseResultIs(true));
  EXPECT_THAT(registry.lightingColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  registry.clearStyleAttributeProperties();
  EXPECT_THAT(registry.lightingColor.get(), Optional(Color(RGBA(0, 255, 0, 255))));
  PropertyRegistry child;
  EXPECT_THAT(child.inheritFrom(registry).lightingColor.get(),
              Optional(Color(RGBA(255, 255, 255, 255))));
  EXPECT_THAT(child.parsePresentationAttribute("lighting-color", "inherit"), ParseResultIs(true));
  EXPECT_THAT(child.inheritFrom(registry).lightingColor.get(),
              Optional(Color(RGBA(0, 255, 0, 255))));
}

TEST(PropertyRegistry, InheritInPlaceDropsInlineResourceColorOrigins) {
  // A `style` color over a presentation-attribute color keeps both origins until the cascade
  // resolves them; the inherited result carries only the resolved value, as a newly built
  // registry with the same properties does.
  PropertyRegistry child;
  EXPECT_THAT(child.parsePresentationAttribute("stop-color", "red"), ParseResultIs(true));
  child.parseStyle("stop-color: blue");
  PropertyRegistry resolved;
  resolved.stopColor = child.stopColor;
  resolved.unparsedProperties = child.unparsedProperties;
  ASSERT_THAT(child, Ne(resolved)) << "the inline origin must be retained before inheriting";

  PropertyRegistry parent;
  parent.parseStyle("color: lime");
  child.inherit(parent);
  resolved.color = child.color;

  EXPECT_THAT(child, Eq(resolved));
  EXPECT_THAT(child.stopColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
}

TEST(PropertyRegistry, ResourceColorInlineStylesPreserveAttributeUpdatesAndClearing) {
  PropertyRegistry registry;
  EXPECT_THAT(registry.parsePresentationAttribute("stop-color", "red"), ParseResultIs(true));
  registry.parseStyle("stop-color: blue !important");
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  EXPECT_THAT(registry.parsePresentationAttribute("stop-color", "lime"), ParseResultIs(true));
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  registry.clearStyleAttributeProperties();
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 255, 0, 255))));

  registry.parseStyle("stop-color: red");
  const css::Declaration declaration =
      css::CSS::ParseStyleAttribute("stop-color: blue !important").front();
  EXPECT_THAT(registry.parseProperty(declaration, Specificity::FromABC(1, 0, 0)), Eq(std::nullopt));
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  registry.clearStyleAttributeProperties();
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
}

TEST(PropertyRegistry, ResourceColorInlineStylesKeepExplicitOverrides) {
  PropertyRegistry registry;
  registry.stopColor.set(Color(RGBA(255, 255, 255, 255)), Specificity::Override());
  registry.parseStyle("stop-color: blue !important");
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(255, 255, 255, 255))));
  registry.stopColor.set(Color(RGBA(0, 255, 0, 255)), Specificity::Override());
  registry.clearStyleAttributeProperties();
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 255, 0, 255))));
}

TEST(PropertyRegistry, ResourceColorDirectMutationsSurviveComputation) {
  PropertyRegistry registry;
  registry.parseStyle("stop-color: red");
  registry.stopColor.clear();
  ParseWarningSink warnings;
  registry.resolveElementColors(warnings);
  EXPECT_THAT(registry.stopColor.isSpecified(), testing::IsFalse());
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 0, 0, 255))));

  registry.parseStyle("stop-color: red");
  registry.stopColor.substitute(Color(RGBA(0, 255, 0, 255)));
  registry.resolveElementColors(warnings);
  EXPECT_THAT(registry.stopColor.get(), Optional(Color(RGBA(0, 255, 0, 255))));
}

TEST(PropertyRegistry, NegativeFilterAmountsRejectTheEntireDeclaration) {
  for (std::string_view function :
       {"brightness", "contrast", "grayscale", "invert", "opacity", "saturate", "sepia"}) {
    for (std::string_view amount : {"-1", "-10%"}) {
      const std::string input =
          "filter: " + std::string(function) + "(" + std::string(amount) + ")";
      SCOPED_TRACE(input);
      PropertyRegistry registry;
      registry.parseStyle("filter: blur(2px)");
      const css::Declaration declaration = css::CSS::ParseStyleAttribute(input).front();
      EXPECT_THAT(registry.parseProperty(declaration, Specificity::StyleAttribute()),
                  ParseErrorIs("Negative value not allowed for " + std::string(function) + "()"));
      EXPECT_THAT(registry.filter.get(),
                  Optional(testing::ElementsAre(FilterBlurIs(2.0, Lengthd::Unit::Px))));
    }
  }
}

TEST(PropertyRegistry, FilterAmountErrorsUseCanonicalFunctionNames) {
  for (const auto& [authored, canonical] :
       {std::pair{"BRIGHTNESS", "brightness"}, std::pair{"CONTRAST", "contrast"},
        std::pair{"SATURATE", "saturate"}, std::pair{"OpAcItY", "opacity"}}) {
    const std::string input = "filter: " + std::string(authored) + "(-1)";
    SCOPED_TRACE(input);
    PropertyRegistry registry;
    const css::Declaration declaration = css::CSS::ParseStyleAttribute(input).front();
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Negative value not allowed for " + std::string(canonical) + "()"));
  }
}

TEST(PropertyRegistry, FilterSingleOperandAmountsRejectStyleTrailingValues) {
  for (std::string_view function :
       {"brightness", "contrast", "grayscale", "invert", "opacity", "saturate", "sepia"}) {
    for (std::string_view first : {"0.5", "50%"}) {
      for (std::string_view tail : {" 2", " \t2\n", ",2", " bogus", " calc(2)", " [2]"}) {
        const std::string input =
            "filter: " + std::string(function) + "(" + std::string(first) + std::string(tail) + ")";
        SCOPED_TRACE(input);
        PropertyRegistry registry;
        ASSERT_THAT(registry.parseStyle("filter: opacity(0)"), testing::IsTrue());
        ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
        const auto declarations = css::CSS::ParseStyleAttribute(input);
        ASSERT_THAT(declarations, testing::SizeIs(1));
        EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity::StyleAttribute()),
                    ParseErrorIs(testing::_));
        EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
      }
    }
  }
}

TEST(PropertyRegistry, FilterSingleOperandAmountsRejectPresentationTrailingValues) {
  for (std::string_view function :
       {"brightness", "contrast", "grayscale", "invert", "opacity", "saturate", "sepia"}) {
    for (std::string_view first : {"0.5", "50%"}) {
      for (std::string_view tail : {" 2", " \t2\n", ",2", " bogus", " calc(2)", " [2]"}) {
        const std::string input =
            std::string(function) + "(" + std::string(first) + std::string(tail) + ")";
        SCOPED_TRACE(input);
        PropertyRegistry registry;
        ASSERT_THAT(registry.parsePresentationAttribute("filter", "opacity(0)"),
                    ParseResultIs(true));
        ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
        EXPECT_THAT(registry.parsePresentationAttribute("filter", input), ParseErrorIs(testing::_));
        EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
      }
    }
  }
}

TEST(PropertyRegistry, FilterSingleOperandHueRejectsStyleTrailingValues) {
  for (std::string_view first : {"0", "90deg", "0.25turn"}) {
    for (std::string_view tail :
         {" 180deg", " \t180deg\n", ",180deg", " bogus", " calc(180deg)", " [180deg]"}) {
      const std::string input =
          "filter: hue-rotate(" + std::string(first) + std::string(tail) + ")";
      SCOPED_TRACE(input);
      PropertyRegistry registry;
      ASSERT_THAT(registry.parseStyle("filter: opacity(0)"), testing::IsTrue());
      ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
      const auto declarations = css::CSS::ParseStyleAttribute(input);
      ASSERT_THAT(declarations, testing::SizeIs(1));
      EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity::StyleAttribute()),
                  ParseErrorIs(testing::_));
      EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    }
  }
}

TEST(PropertyRegistry, FilterSingleOperandHueRejectsPresentationTrailingValues) {
  for (std::string_view first : {"0", "90deg", "0.25turn"}) {
    for (std::string_view tail :
         {" 180deg", " \t180deg\n", ",180deg", " bogus", " calc(180deg)", " [180deg]"}) {
      const std::string input = "hue-rotate(" + std::string(first) + std::string(tail) + ")";
      SCOPED_TRACE(input);
      PropertyRegistry registry;
      ASSERT_THAT(registry.parsePresentationAttribute("filter", "opacity(0)"), ParseResultIs(true));
      ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
      EXPECT_THAT(registry.parsePresentationAttribute("filter", input), ParseErrorIs(testing::_));
      EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    }
  }
}

TEST(PropertyRegistry, FilterSingleOperandStyleRejectsWholeChain) {
  for (std::string_view function : {"brightness", "contrast", "grayscale", "invert", "opacity",
                                    "saturate", "sepia", "hue-rotate"}) {
    const std::string input =
        "filter: brightness(1) " + std::string(function) + "(0 bogus) opacity(1)";
    SCOPED_TRACE(input);
    PropertyRegistry registry;
    ASSERT_THAT(registry.parseStyle("filter: opacity(0)"), testing::IsTrue());
    ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    const auto declarations = css::CSS::ParseStyleAttribute(input);
    ASSERT_THAT(declarations, testing::SizeIs(1));
    EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity::StyleAttribute()),
                ParseErrorIs(testing::_));
    EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
  }
}

TEST(PropertyRegistry, FilterSingleOperandPresentationRejectsWholeChain) {
  for (std::string_view function : {"brightness", "contrast", "grayscale", "invert", "opacity",
                                    "saturate", "sepia", "hue-rotate"}) {
    const std::string input = "brightness(1) " + std::string(function) + "(0 bogus) opacity(1)";
    SCOPED_TRACE(input);
    PropertyRegistry registry;
    ASSERT_THAT(registry.parsePresentationAttribute("filter", "opacity(0)"), ParseResultIs(true));
    ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    EXPECT_THAT(registry.parsePresentationAttribute("filter", input), ParseErrorIs(testing::_));
    EXPECT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
  }
}

TEST(PropertyRegistry, FilterSingleOperandValidStyleValuesReplacePriorFilter) {
  struct Operands {
    std::string_view amount;
    double amountValue;
    std::string_view angle;
    double angleDegrees;
  };
  for (const Operands args :
       {Operands{"", 1.0, "", 0.0}, Operands{" /* comment */ ", 1.0, " /* comment */ 0 ", 0.0},
        Operands{" \t0.5 /* comment */ ", 0.5, " \t90deg /* comment */ ", 90.0},
        Operands{" \t50%\n", 0.5, " \t0.25turn\n", 90.0}}) {
    const std::string amount(args.amount);
    const std::string input = "filter: brightness(" + amount + ") contrast(" + amount +
                              ") grayscale(" + amount + ") invert(" + amount + ") opacity(" +
                              amount + ") saturate(" + amount + ") sepia(" + amount +
                              ") hue-rotate(" + std::string(args.angle) + ")";
    SCOPED_TRACE(input);
    PropertyRegistry registry;
    ASSERT_THAT(registry.parseStyle("filter: opacity(0)"), testing::IsTrue());
    ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    const auto declarations = css::CSS::ParseStyleAttribute(input);
    ASSERT_THAT(declarations, testing::SizeIs(1));
    EXPECT_THAT(registry.parseProperty(declarations.front(), Specificity::StyleAttribute()),
                Eq(std::nullopt));
    EXPECT_THAT(registry.filter.get(),
                Optional(testing::ElementsAre(
                    FilterBrightnessIs(args.amountValue), FilterContrastIs(args.amountValue),
                    FilterGrayscaleIs(args.amountValue), FilterInvertIs(args.amountValue),
                    FilterOpacityIs(args.amountValue), FilterSaturateIs(args.amountValue),
                    FilterSepiaIs(args.amountValue), FilterHueRotateIs(args.angleDegrees, 0.0))));
  }
}

TEST(PropertyRegistry, FilterSingleOperandValidPresentationValuesReplacePriorFilter) {
  struct Operands {
    std::string_view amount;
    double amountValue;
    std::string_view angle;
    double angleDegrees;
  };
  for (const Operands args :
       {Operands{"", 1.0, "", 0.0}, Operands{" /* comment */ ", 1.0, " /* comment */ 0 ", 0.0},
        Operands{" \t0.5 /* comment */ ", 0.5, " \t90deg /* comment */ ", 90.0},
        Operands{" \t50%\n", 0.5, " \t0.25turn\n", 90.0}}) {
    const std::string amount(args.amount);
    const std::string input = "brightness(" + amount + ") contrast(" + amount + ") grayscale(" +
                              amount + ") invert(" + amount + ") opacity(" + amount +
                              ") saturate(" + amount + ") sepia(" + amount + ") hue-rotate(" +
                              std::string(args.angle) + ")";
    SCOPED_TRACE(input);
    PropertyRegistry registry;
    ASSERT_THAT(registry.parsePresentationAttribute("filter", "opacity(0)"), ParseResultIs(true));
    ASSERT_THAT(registry.filter.get(), Optional(testing::ElementsAre(FilterOpacityIs(0.0))));
    EXPECT_THAT(registry.parsePresentationAttribute("filter", input), ParseResultIs(true));
    EXPECT_THAT(registry.filter.get(),
                Optional(testing::ElementsAre(
                    FilterBrightnessIs(args.amountValue), FilterContrastIs(args.amountValue),
                    FilterGrayscaleIs(args.amountValue), FilterInvertIs(args.amountValue),
                    FilterOpacityIs(args.amountValue), FilterSaturateIs(args.amountValue),
                    FilterSepiaIs(args.amountValue), FilterHueRotateIs(args.angleDegrees, 0.0))));
  }
}

TEST(PropertyRegistry, DropShadowRejectsUnitlessStyleLengthsWithoutPartialMutation) {
  for (std::string_view invalid : {"drop-shadow(4 5)", "drop-shadow(0 5)", "drop-shadow(4px 5px 2)",
                                   "brightness(2) drop-shadow(4 5) opacity(0.5)"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("filter: opacity(0.25)");
    const auto declaration = css::CSS::ParseStyleAttribute("filter: " + std::string(invalid)).at(0);
    EXPECT_TRUE(registry.parseProperty(declaration, Specificity::StyleAttribute()).has_value());
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::ElementsAre(FilterOpacityIs(0.25)));
  }
}

TEST(PropertyRegistry, DropShadowRejectsNegativeStandardDeviation) {
  for (std::string_view invalid :
       {"drop-shadow(1px 2px -3px)", "drop-shadow(red -1px -2px -0.5em)"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const auto declaration = css::CSS::ParseStyleAttribute("filter: " + std::string(invalid)).at(0);
    EXPECT_TRUE(registry.parseProperty(declaration, Specificity()).has_value());
    EXPECT_TRUE(registry.parsePresentationAttribute("filter", invalid).hasError());
    EXPECT_FALSE(registry.filter.isSpecified());
  }
  PropertyRegistry presentation;
  EXPECT_TRUE(presentation.parsePresentationAttribute("filter", "drop-shadow(1 2 -3)").hasError());
}

TEST(PropertyRegistry, DropShadowAllowsPresentationUnitsAndUnitlessZero) {
  PropertyRegistry presentation;
  EXPECT_THAT(presentation.parsePresentationAttribute("filter", "drop-shadow(blue -4 5 2)"),
              ParseResultIs(true));
  EXPECT_THAT(*presentation.filter.getStoredValue(),
              testing::ElementsAre(FilterDropShadowIs(Lengthd(-4), Lengthd(5), Lengthd(2),
                                                      Color(RGBA(0, 0, 255, 255)))));
  PropertyRegistry style;
  style.parseStyle("filter: drop-shadow(0 0 0 blue)");
  ASSERT_TRUE(style.filter.isSpecified());
  EXPECT_THAT(*style.filter.getStoredValue(),
              testing::ElementsAre(FilterDropShadowIs(Lengthd(0), Lengthd(0), Lengthd(0),
                                                      Color(RGBA(0, 0, 255, 255)))));
}

TEST(PropertyRegistry, FilterParsing) {
  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("filter", "blur(4)"), ParseResultIs(true));
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(),
                testing::ElementsAre(FilterBlurIs(4.0, Lengthd::Unit::None)));
  }

  {
    PropertyRegistry registry;
    EXPECT_TRUE(registry.parseStyle("filter: blur(4)"));
    EXPECT_FALSE(registry.filter.isSpecified());
  }

  {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("filter", "blur(-4)"),
                ParseErrorIs("Negative value not allowed for blur()"));
  }

  for (const char* value : {"blur(4 8)", "blur(4,8)", "blur(4px 8px)", "blur(4px,8px)"}) {
    PropertyRegistry registry;
    EXPECT_THAT(registry.parsePresentationAttribute("filter", value),
                ParseErrorIs("Unexpected extra values in blur()"));
    EXPECT_FALSE(registry.filter.isSpecified());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: none");
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::IsEmpty());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle(
        "filter: blur(2px) hue-rotate(0.5turn) brightness(50%) contrast(2) grayscale() "
        "invert(25%) opacity(0.4) saturate(3) sepia() url(#f)");
    ASSERT_TRUE(registry.filter.isSpecified());
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(
                             FilterBlurIs(2.0, Lengthd::Unit::Px), FilterHueRotateIs(180.0, 0.0),
                             FilterBrightnessIs(0.5), FilterContrastIs(2.0), FilterGrayscaleIs(1.0),
                             FilterInvertIs(0.25), FilterOpacityIs(0.4), FilterSaturateIs(3.0),
                             FilterSepiaIs(1.0), FilterReferenceIs("#f")));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: drop-shadow(red 1px 2px 3px)");
    ASSERT_TRUE(registry.filter.isSpecified());
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(FilterDropShadowIs(
                             Lengthd(1, Lengthd::Unit::Px), Lengthd(2, Lengthd::Unit::Px),
                             Lengthd(3, Lengthd::Unit::Px), Color(RGBA(0xFF, 0, 0, 0xFF)))));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: blur(1%)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid blur value"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: brightness(-1)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Negative value not allowed for brightness()"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: drop-shadow(1px)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Expected offset-y for drop-shadow"));
  }
}

TEST(PropertyRegistry, SystemColorsInColorProperties) {
  // Every system color of CSS Color 4 and every deprecated one, in the spelling of the spec.
  for (const std::string_view name : {"AccentColor",
                                      "AccentColorText",
                                      "ActiveText",
                                      "ButtonBorder",
                                      "ButtonFace",
                                      "ButtonText",
                                      "Canvas",
                                      "CanvasText",
                                      "Field",
                                      "FieldText",
                                      "GrayText",
                                      "Highlight",
                                      "HighlightText",
                                      "LinkText",
                                      "Mark",
                                      "MarkText",
                                      "SelectedItem",
                                      "SelectedItemText",
                                      "VisitedText",
                                      "ActiveBorder",
                                      "ActiveCaption",
                                      "AppWorkspace",
                                      "Background",
                                      "ButtonHighlight",
                                      "ButtonShadow",
                                      "CaptionText",
                                      "InactiveBorder",
                                      "InactiveCaption",
                                      "InactiveCaptionText",
                                      "InfoBackground",
                                      "InfoText",
                                      "Menu",
                                      "MenuText",
                                      "Scrollbar",
                                      "ThreeDDarkShadow",
                                      "ThreeDFace",
                                      "ThreeDHighlight",
                                      "ThreeDLightShadow",
                                      "ThreeDShadow",
                                      "Window",
                                      "WindowFrame",
                                      "WindowText"}) {
    const std::string lower = StringUtils::ToLowerAscii(name);
    std::string upper(name);
    std::transform(upper.begin(), upper.end(), upper.begin(), [](char ch) {
      return ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 32) : ch;
    });
    const std::optional<Color> color = Color::ByName(lower);
    if (!color) {
      ADD_FAILURE() << name << " is not a color";
      continue;
    }

    for (const std::string& spelling : {std::string(name), lower, upper}) {
      SCOPED_TRACE(spelling);
      PropertyRegistry style;
      style.parseStyle("fill: " + spelling + "; stroke: " + spelling + "; stop-color: " + spelling +
                       "; flood-color: " + spelling + "; filter: drop-shadow(1px 2px 3px " +
                       spelling + ")");
      PropertyRegistry attributes;
      for (const std::string_view property : {"fill", "stroke", "stop-color", "flood-color"}) {
        EXPECT_THAT(attributes.parsePresentationAttribute(property, spelling), ParseResultIs(true))
            << property;
      }
      EXPECT_THAT(attributes.parsePresentationAttribute(
                      "filter", "drop-shadow(1px 2px 3px " + spelling + ")"),
                  ParseResultIs(true));

      for (const PropertyRegistry* registry : {&style, &attributes}) {
        SCOPED_TRACE(registry == &style ? "style" : "presentation attributes");
        const auto isSolidColor = Optional(PaintServer(PaintServer::Solid(*color)));
        EXPECT_THAT(registry->fill.get(), isSolidColor);
        EXPECT_THAT(registry->stroke.get(), isSolidColor);
        EXPECT_THAT(registry->stopColor.get(), Optional(*color));
        EXPECT_THAT(registry->floodColor.get(), Optional(*color));
        ASSERT_TRUE(registry->filter.isSpecified());
        EXPECT_THAT(*registry->filter.getStoredValue(),
                    testing::ElementsAre(FilterDropShadowIs(
                        Lengthd(1, Lengthd::Unit::Px), Lengthd(2, Lengthd::Unit::Px),
                        Lengthd(3, Lengthd::Unit::Px), *color)));
      }
    }
  }
}

TEST(PropertyRegistry, TransformPresentationAttribute) {
  SVGDocument document;
  SVGRectElement rect = SVGRectElement::Create(document);
  PropertyRegistry registry;

  EXPECT_THAT(
      registry.parsePresentationAttribute("transform", "translate(10 20)", rect.entityHandle()),
      ParseResultIs(true));
  ASSERT_TRUE(rect.entityHandle().all_of<components::TransformComponent>());
  EXPECT_TRUE(rect.entityHandle().get<components::TransformComponent>().transform.isSpecified());
}

TEST(PropertyRegistry, TransformOriginStrokeMiterlimitAndFilterEdgeCases) {
  {
    PropertyRegistry registry;
    registry.parseStyle("transform-origin: left top");
    const TransformOrigin origin = registry.transformOrigin.get().value();
    EXPECT_EQ(origin.x, Lengthd(0, Lengthd::Unit::Percent));
    EXPECT_EQ(origin.y, Lengthd(0, Lengthd::Unit::Percent));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("transform-origin: right bottom");
    const TransformOrigin origin = registry.transformOrigin.get().value();
    EXPECT_EQ(origin.x, Lengthd(100, Lengthd::Unit::Percent));
    EXPECT_EQ(origin.y, Lengthd(100, Lengthd::Unit::Percent));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("transform-origin: center center");
    const TransformOrigin origin = registry.transformOrigin.get().value();
    EXPECT_EQ(origin.x, Lengthd(50, Lengthd::Unit::Percent));
    EXPECT_EQ(origin.y, Lengthd(50, Lengthd::Unit::Percent));
  }

  {
    PropertyRegistry defaults;
    EXPECT_THAT(defaults.transformBox.get(), Optional(TransformBox::ViewBox));

    constexpr std::pair<std::string_view, TransformBox> kCases[] = {
        {"content-box", TransformBox::ContentBox}, {"border-box", TransformBox::BorderBox},
        {"fill-box", TransformBox::FillBox},       {"stroke-box", TransformBox::StrokeBox},
        {"view-box", TransformBox::ViewBox},       {"FILL-BOX", TransformBox::FillBox},
    };
    for (const auto& [keyword, expected] : kCases) {
      SCOPED_TRACE(keyword);
      PropertyRegistry registry;
      registry.parseStyle(std::string("transform-box: ") + std::string(keyword));
      EXPECT_THAT(registry.transformBox.get(), Optional(expected));
    }

    PropertyRegistry parent;
    parent.parseStyle("transform-box: fill-box");
    PropertyRegistry child;
    EXPECT_THAT(child.inheritFrom(parent).transformBox.get(), Optional(TransformBox::ViewBox));

    PropertyRegistry explicitInherit;
    explicitInherit.parseStyle("transform-box: inherit");
    EXPECT_THAT(explicitInherit.inheritFrom(parent).transformBox.get(),
                Optional(TransformBox::FillBox));

    PropertyRegistry invalid;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("transform-box: padding-box").at(0);
    EXPECT_THAT(invalid.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid transform-box value"));
    css::Declaration extra =
        css::CSS::ParseStyleAttribute("transform-box: fill-box view-box").at(0);
    EXPECT_THAT(invalid.parseProperty(extra, Specificity()),
                ParseErrorIs("Invalid transform-box value"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-miterlimit: 7");
    EXPECT_THAT(registry.strokeMiterlimit.get(), Optional(7.0));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("stroke-miterlimit: invalid").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()), ParseErrorIs("Invalid number"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("stroke-miterlimit: 1 2").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()), ParseErrorIs("Invalid number"));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate(200grad) hue-rotate(3.141592653589793rad)");
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(FilterHueRotateIs(180.0, 0.0),
                                              FilterHueRotateIs(180.0, 1e-9)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate(0)");
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(FilterHueRotateIs(0.0, 0.0)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: url(\"#quoted\")");
    const auto& effects = (*registry.filter.getStoredValue());
    EXPECT_THAT(effects, testing::ElementsAre(FilterReferenceIs("#quoted")));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: drop-shadow(1px 2px red)");
    const auto& shadow =
        (*registry.filter.getStoredValue()).front().get<FilterEffect::DropShadow>();
    EXPECT_EQ(shadow.color, Color(RGBA(0xFF, 0, 0, 0xFF)));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(1% 2px)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Expected offset-x for drop-shadow"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(1px 2%)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Expected offset-y for drop-shadow"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(1px 2px 3%)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected extra values in drop-shadow()"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: contrast(-1)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Negative value not allowed for contrast()"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("filter: saturate(-1)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Negative value not allowed for saturate()"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: drop-shadow(1px 2px 3px red extra)").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected extra values in drop-shadow()"));
  }
}

TEST(PropertyRegistry, FilterOutOfRangeAnglesAndAmountsStayFinite) {
  for (const std::string_view angle : {
           "0",
           "-0",
           "0.0",
           "1e999deg",
           "-1e999deg",
           "1e999grad",
           "-1e999grad",
           "1e999rad",
           "-1e999rad",
           "1e308rad",
           "-1e308rad",
           "1e999turn",
           "-1e999turn",
           "1e307turn",
           "-1e307turn",
           "calc(1e308deg * 10)",
           "calc(infinity * 1deg)",
           "calc(-infinity * 1deg)",
       }) {
    SCOPED_TRACE(angle);
    PropertyRegistry registry;
    registry.parseStyle("filter: hue-rotate(" + std::string(angle) + ")");
    ASSERT_NE(registry.filter.getStoredValue(), nullptr);
    const auto& effects = *registry.filter.getStoredValue();
    EXPECT_THAT(effects, testing::ElementsAre(FilterHueRotateIs(0.0, 0.0)));
  }

  constexpr double kMax = std::numeric_limits<double>::max();
  {
    PropertyRegistry registry;
    registry.parseStyle(
        "filter: brightness(calc(1e308 * 10)) brightness(calc(infinity)) "
        "contrast(calc(1e308 * 10)) saturate(calc(1e308 * 10))");
    ASSERT_NE(registry.filter.getStoredValue(), nullptr);
    const auto& effects = *registry.filter.getStoredValue();
    ASSERT_EQ(effects.size(), 4u);
    EXPECT_DOUBLE_EQ(effects[0].get<FilterEffect::Brightness>().amount, kMax);
    EXPECT_DOUBLE_EQ(effects[1].get<FilterEffect::Brightness>().amount, kMax);
    EXPECT_DOUBLE_EQ(effects[2].get<FilterEffect::Contrast>().amount, kMax);
    EXPECT_DOUBLE_EQ(effects[3].get<FilterEffect::Saturate>().amount, kMax);
  }
}

TEST(PropertyRegistry, DecorationThicknessGrammarAndShorthandReset) {
  PropertyRegistry properties;
  properties.parseStyle("text-decoration-thickness:3px");
  EXPECT_THAT(properties.textDecorationThickness.get()->value, LengthValueIs(3, Lengthd::Unit::Px));
  properties.parseStyle("text-decoration:underline");
  EXPECT_EQ(properties.textDecorationThickness.get()->kind, TextDecorationThickness::Kind::Auto);
  properties.parseStyle("text-decoration:4px overline");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Overline));
  EXPECT_THAT(properties.textDecorationThickness.get()->value, LengthValueIs(4, Lengthd::Unit::Px));
  properties.parseStyle("text-decoration:underline nonsense");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Overline));
  EXPECT_THAT(properties.textDecorationThickness.get()->value, LengthValueIs(4, Lengthd::Unit::Px));
  properties.parseStyle("text-decoration-thickness:-1px");
  EXPECT_THAT(properties.textDecorationThickness.get()->value,
              LengthValueIs(-1, Lengthd::Unit::Px));
  properties.parseStyle("text-decoration-thickness:1e999px");
  EXPECT_THAT(properties.textDecorationThickness.get()->value,
              LengthValueIs(std::numeric_limits<double>::max(), Lengthd::Unit::Px));
  properties.parseStyle("text-decoration-thickness:from-font");
  EXPECT_EQ(properties.textDecorationThickness.get()->kind,
            TextDecorationThickness::Kind::FromFont);
  for (const auto value : {"thin", "1px 2px", "2", "1unknown", "calc()", "calc(1px + 2deg)"}) {
    properties.parseStyle("text-decoration-thickness:" + std::string(value));
    EXPECT_EQ(properties.textDecorationThickness.get()->kind,
              TextDecorationThickness::Kind::FromFont);
  }
}

TEST(PropertyRegistry, DecorationThicknessCascadeAndCssWideKeywords) {
  PropertyRegistry properties;
  properties.parseStyle("text-decoration-thickness:8px!important;text-decoration:underline 2px");
  EXPECT_THAT(properties.textDecorationThickness.get()->value, LengthValueIs(8, Lengthd::Unit::Px));
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Underline));
  properties.parseStyle("text-decoration:initial!important");
  EXPECT_EQ(properties.textDecorationThickness.state, PropertyState::ExplicitInitial);
  EXPECT_EQ(properties.textDecoration.state, PropertyState::ExplicitInitial);
  properties.parseStyle("text-decoration:inherit!important");
  EXPECT_EQ(properties.textDecorationThickness.state, PropertyState::Inherit);
  properties.parseStyle("text-decoration:unset!important");
  EXPECT_EQ(properties.textDecorationThickness.state, PropertyState::ExplicitUnset);
}

TEST(PropertyRegistry, DecorationLineLonghandGrammar) {
  PropertyRegistry properties;
  properties.parseStyle("text-decoration-line:overline line-through");
  EXPECT_THAT(properties.textDecoration.get(),
              Optional(TextDecoration::Overline | TextDecoration::LineThrough));
  properties.parseStyle("text-decoration-line:none");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::None));
  properties.parseStyle("text-decoration-line:blink");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Blink));
  properties.parseStyle("text-decoration-line:underline");
  for (const auto value : {"underline underline", "none underline", "blink blink", "none blink",
                           "dotted", "red", "1px", "underline, overline"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-decoration-line:" + std::string(value));
    EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Underline));
  }
}

TEST(PropertyRegistry, DecorationStyleLonghandGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Solid));
  for (const auto [value, expected] : {std::pair{"double", TextDecorationStyle::Double},
                                       std::pair{"DOTTED", TextDecorationStyle::Dotted},
                                       std::pair{"dashed", TextDecorationStyle::Dashed},
                                       std::pair{"wavy", TextDecorationStyle::Wavy},
                                       std::pair{"solid", TextDecorationStyle::Solid}}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-decoration-style:" + std::string(value));
    EXPECT_THAT(properties.textDecorationStyle.get(), Optional(expected));
  }
  properties.parseStyle("text-decoration-style:wavy");
  for (const auto value : {"underline", "wavy dotted", "red", "1px", "none"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-decoration-style:" + std::string(value));
    EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Wavy));
  }
}

TEST(PropertyRegistry, DecorationColorLonghandGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textDecorationColor.get(), testing::Eq(std::nullopt));
  properties.parseStyle("text-decoration-color:blue");
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  properties.parseStyle("text-decoration-color:currentcolor");
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(Color::CurrentColor())));
  properties.parseStyle("text-decoration-color:#0102037f");
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(1, 2, 3, 0x7f))));
  for (const auto value : {"underline", "dotted", "red blue", "1px"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-decoration-color:" + std::string(value));
    EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(1, 2, 3, 0x7f))));
  }
  properties.parseStyle("text-decoration-color:initial");
  EXPECT_THAT(properties.textDecorationColor.get(), testing::Eq(std::nullopt));
}

TEST(PropertyRegistry, UnderlineOffsetGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Auto)));
  properties.parseStyle("text-underline-offset:3px");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::AllOf(
          testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
          testing::Field(&TextUnderlineOffset::value, LengthValueIs(3, Lengthd::Unit::Px)))));
  properties.parseStyle("text-underline-offset:-2.5px");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::AllOf(
          testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
          testing::Field(&TextUnderlineOffset::value, LengthValueIs(-2.5, Lengthd::Unit::Px)))));
  properties.parseStyle("text-underline-offset:25%");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::AllOf(
          testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
          testing::Field(&TextUnderlineOffset::value, LengthValueIs(25, Lengthd::Unit::Percent)))));
  properties.parseStyle("text-underline-offset:0");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::AllOf(
          testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
          testing::Field(&TextUnderlineOffset::value, LengthValueIs(0, Lengthd::Unit::None)))));
  for (const auto value : {"4", "from-font", "1px 2px", "bogus"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-underline-offset:" + std::string(value));
    EXPECT_THAT(
        properties.textUnderlineOffset.get(),
        Optional(testing::AllOf(
            testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
            testing::Field(&TextUnderlineOffset::value, LengthValueIs(0, Lengthd::Unit::None)))));
  }
  for (const auto [value, expectedUnit] :
       {std::pair{"1ch", Lengthd::Unit::Ch}, std::pair{"1ex", Lengthd::Unit::Ex},
        std::pair{"1vw", Lengthd::Unit::Vw}}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-underline-offset:" + std::string(value));
    EXPECT_THAT(properties.textUnderlineOffset.get(),
                Optional(testing::AllOf(
                    testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length),
                    testing::Field(&TextUnderlineOffset::value, LengthValueIs(1, expectedUnit)))));
  }
  properties.parseStyle("text-underline-offset:calc(1ch)");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Length)));
  EXPECT_TRUE(properties.textUnderlineOffset.get()->value.hasMathExpr());
  properties.parseStyle("text-underline-offset:auto");
  EXPECT_THAT(
      properties.textUnderlineOffset.get(),
      Optional(testing::Field(&TextUnderlineOffset::kind, TextUnderlineOffset::Kind::Auto)));
}

TEST(PropertyRegistry, UnderlinePositionGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textUnderlinePosition.get(), Optional(TextUnderlinePosition::Auto));
  properties.parseStyle("text-underline-position:under");
  EXPECT_THAT(properties.textUnderlinePosition.get(), Optional(TextUnderlinePosition::Under));
  properties.parseStyle("text-underline-position:from-font");
  EXPECT_THAT(properties.textUnderlinePosition.get(), Optional(TextUnderlinePosition::FromFont));
  properties.parseStyle("text-underline-position:left under");
  EXPECT_THAT(properties.textUnderlinePosition.get(),
              Optional(TextUnderlinePosition::Under | TextUnderlinePosition::Left));
  properties.parseStyle("text-underline-position:from-font right");
  EXPECT_THAT(properties.textUnderlinePosition.get(),
              Optional(TextUnderlinePosition::FromFont | TextUnderlinePosition::Right));
  for (const auto value : {"auto under", "from-font under", "left right", "under under",
                           "left left", "1px", "bogus"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-underline-position:" + std::string(value));
    EXPECT_THAT(properties.textUnderlinePosition.get(),
                Optional(TextUnderlinePosition::FromFont | TextUnderlinePosition::Right));
  }
}

TEST(PropertyRegistry, TextShadowGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textShadow.get(), Optional(testing::IsEmpty()));
  properties.parseStyle("text-shadow:2px -3px 4px red, blue 1px 2px");
  EXPECT_THAT(properties.textShadow.get(),
              Optional(testing::ElementsAre(
                  testing::AllOf(
                      testing::Field(&TextShadow::offsetX, LengthValueIs(2, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::offsetY, LengthValueIs(-3, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::blurRadius, LengthValueIs(4, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::color, Optional(Color(RGBA(255, 0, 0, 255))))),
                  testing::AllOf(
                      testing::Field(&TextShadow::offsetX, LengthValueIs(1, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::offsetY, LengthValueIs(2, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::blurRadius, LengthValueIs(0, Lengthd::Unit::Px)),
                      testing::Field(&TextShadow::color, Optional(Color(RGBA(0, 0, 255, 255))))))));
  const auto valid = properties.textShadow.get();
  for (const auto value : {"1px", "1px 2px -1px", "1% 2px", "1 2", "red 1px 2px blue",
                           "1px red 2px", "none, 1px 2px red", "1px 2px, "}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-shadow:" + std::string(value));
    EXPECT_EQ(properties.textShadow.get(), valid);
  }
  properties.parseStyle("text-shadow:1ch 2vw 0 blue, calc(1ch) 1vh 1ex red");
  EXPECT_THAT(
      properties.textShadow.get(),
      Optional(testing::ElementsAre(
          testing::AllOf(
              testing::Field(&TextShadow::offsetX, LengthValueIs(1, Lengthd::Unit::Ch)),
              testing::Field(&TextShadow::offsetY, LengthValueIs(2, Lengthd::Unit::Vw)),
              testing::Field(&TextShadow::blurRadius, LengthValueIs(0, Lengthd::Unit::None)),
              testing::Field(&TextShadow::color, Optional(Color(RGBA(0, 0, 255, 255))))),
          testing::AllOf(
              testing::Field(&TextShadow::offsetY, LengthValueIs(1, Lengthd::Unit::Vh)),
              testing::Field(&TextShadow::blurRadius, LengthValueIs(1, Lengthd::Unit::Ex)),
              testing::Field(&TextShadow::color, Optional(Color(RGBA(255, 0, 0, 255))))))));
  properties.parseStyle("text-shadow:none");
  EXPECT_THAT(properties.textShadow.get(), Optional(testing::IsEmpty()));
  // More than kMaximumTextShadows entries are rejected.
  std::string tooMany;
  for (std::size_t i = 0; i <= kMaximumTextShadows; ++i) {
    if (i != 0) {
      tooMany += ",";
    }
    tooMany += "1px 2px red";
  }
  properties.parseStyle("text-shadow:" + tooMany);
  EXPECT_THAT(properties.textShadow.get(), Optional(testing::IsEmpty()));
}

TEST(PropertyRegistry, TextEmphasisLonghandsAndShorthandGrammar) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textEmphasisStyle.get(),
              Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::None)));
  EXPECT_THAT(properties.textEmphasisColor.get(), testing::Eq(std::nullopt));
  EXPECT_THAT(
      properties.textEmphasisPosition.get(),
      Optional(testing::AllOf(
          testing::Field(&TextEmphasisPosition::horizontal, TextEmphasisPosition::Horizontal::Over),
          testing::Field(&TextEmphasisPosition::vertical, TextEmphasisPosition::Vertical::Right))));

  properties.parseStyle("text-emphasis-position:left under");
  EXPECT_THAT(properties.textEmphasisPosition.get(),
              Optional(testing::AllOf(testing::Field(&TextEmphasisPosition::horizontal,
                                                     TextEmphasisPosition::Horizontal::Under),
                                      testing::Field(&TextEmphasisPosition::vertical,
                                                     TextEmphasisPosition::Vertical::Left))));
  // Shorthand sets style and color and does not reset position.
  properties.parseStyle("text-emphasis:open sesame blue");
  EXPECT_THAT(
      properties.textEmphasisStyle.get(),
      Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::OpenSesame)));
  EXPECT_THAT(properties.textEmphasisColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  EXPECT_THAT(properties.textEmphasisPosition.get(),
              Optional(testing::AllOf(testing::Field(&TextEmphasisPosition::horizontal,
                                                     TextEmphasisPosition::Horizontal::Under),
                                      testing::Field(&TextEmphasisPosition::vertical,
                                                     TextEmphasisPosition::Vertical::Left))));
  properties.parseStyle("text-emphasis-style:\"*\"");
  EXPECT_THAT(properties.textEmphasisStyle.get(),
              Optional(testing::AllOf(
                  testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::String),
                  testing::Field(&TextEmphasisStyle::text, RcString("*")))));
  for (const auto value :
       {"filled open", "dot circle", "none dot", "filled \"*\"", "dot red circle", "red blue"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-emphasis:" + std::string(value));
    EXPECT_THAT(
        properties.textEmphasisStyle.get(),
        Optional(testing::Field(&TextEmphasisStyle::kind, TextEmphasisStyle::Kind::String)));
  }
  for (const auto value : {"left", "right", "over under", "left right", "under under"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-emphasis-position:" + std::string(value));
    EXPECT_THAT(properties.textEmphasisPosition.get(),
                Optional(testing::Field(&TextEmphasisPosition::horizontal,
                                        TextEmphasisPosition::Horizontal::Under)));
  }
  properties.parseStyle("text-emphasis-position:under");
  EXPECT_THAT(properties.textEmphasisPosition.get(),
              Optional(testing::AllOf(testing::Field(&TextEmphasisPosition::horizontal,
                                                     TextEmphasisPosition::Horizontal::Under),
                                      testing::Field(&TextEmphasisPosition::vertical,
                                                     TextEmphasisPosition::Vertical::Right))));
}

TEST(PropertyRegistry, DecorationShorthandSetsAndResetsEveryLonghand) {
  PropertyRegistry properties;
  properties.parseStyle("text-decoration:dashed underline blue 3px");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Underline));
  EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Dashed));
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(0, 0, 255, 255))));
  EXPECT_THAT(
      properties.textDecorationThickness.get(),
      Optional(testing::AllOf(
          testing::Field(&TextDecorationThickness::kind, TextDecorationThickness::Kind::Length),
          testing::Field(&TextDecorationThickness::value, LengthValueIs(3, Lengthd::Unit::Px)))));

  // Omitted components reset to their initial values.
  properties.parseStyle("text-decoration:overline");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Overline));
  EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Solid));
  EXPECT_THAT(properties.textDecorationColor.get(), testing::Eq(std::nullopt));

  // Every component is optional, so a color or style alone is valid and resets the line.
  properties.parseStyle("text-decoration:red");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::None));
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(255, 0, 0, 255))));
  properties.parseStyle("text-decoration:wavy");
  EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Wavy));
  EXPECT_THAT(properties.textDecorationColor.get(), testing::Eq(std::nullopt));

  // A repeated component invalidates the declaration and keeps the previous values.
  for (const auto value : {"wavy dotted underline", "red blue underline", "underline wavy wavy"}) {
    SCOPED_TRACE(value);
    properties.parseStyle("text-decoration:" + std::string(value));
    EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Wavy));
  }
}

TEST(PropertyRegistry, DecorationLonghandsCascadeWithShorthand) {
  PropertyRegistry properties;
  properties.parseStyle(
      "text-decoration-style:dotted!important;text-decoration-color:green!important;"
      "text-decoration:underline wavy red");
  EXPECT_THAT(properties.textDecoration.get(), Optional(TextDecoration::Underline));
  EXPECT_THAT(properties.textDecorationStyle.get(), Optional(TextDecorationStyle::Dotted));
  EXPECT_THAT(properties.textDecorationColor.get(), Optional(Color(RGBA(0, 128, 0, 255))));

  PropertyRegistry later;
  later.parseStyle("text-decoration:underline wavy red;text-decoration-style:double");
  EXPECT_THAT(later.textDecorationStyle.get(), Optional(TextDecorationStyle::Double));
  EXPECT_THAT(later.textDecorationColor.get(), Optional(Color(RGBA(255, 0, 0, 255))));

  later.parseStyle("text-decoration:inherit");
  EXPECT_EQ(later.textDecorationStyle.state, PropertyState::Inherit);
  EXPECT_EQ(later.textDecorationColor.state, PropertyState::Inherit);
  later.parseStyle("text-decoration:initial");
  EXPECT_EQ(later.textDecorationStyle.state, PropertyState::ExplicitInitial);
  EXPECT_EQ(later.textDecorationColor.state, PropertyState::ExplicitInitial);
}

TEST(PropertyRegistry, TextDecorationAndDasharrayErrorPaths) {
  {
    PropertyRegistry registry;
    css::Declaration declaration =
        css::CSS::ParseStyleAttribute("text-decoration: underline, overline").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid text-decoration value"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("stroke-dasharray: 1px/2px").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Unexpected tokens after dasharray value"));
  }

  {
    PropertyRegistry registry;
    css::Declaration declaration = css::CSS::ParseStyleAttribute("stroke-dasharray: 1foo").at(0);
    EXPECT_THAT(registry.parseProperty(declaration, Specificity()),
                ParseErrorIs("Invalid unit on length"));
  }
}

TEST(PropertyRegistry, ResolveFontStretch) {
  // narrower from Normal → SemiCondensed.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: narrower");
    registry.resolveFontStretch(static_cast<int>(FontStretch::Normal));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::SemiCondensed)));
  }

  // wider from Normal → SemiExpanded.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: wider");
    registry.resolveFontStretch(static_cast<int>(FontStretch::Normal));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::SemiExpanded)));
  }

  // narrower clamps at UltraCondensed.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: narrower");
    registry.resolveFontStretch(static_cast<int>(FontStretch::UltraCondensed));
    EXPECT_THAT(registry.fontStretch.get(),
                Optional(static_cast<int>(FontStretch::UltraCondensed)));
  }

  // wider clamps at UltraExpanded.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: wider");
    registry.resolveFontStretch(static_cast<int>(FontStretch::UltraExpanded));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::UltraExpanded)));
  }

  // Non-sentinel values are not modified.
  {
    PropertyRegistry registry;
    registry.parseStyle("font-stretch: condensed");
    registry.resolveFontStretch(static_cast<int>(FontStretch::Normal));
    EXPECT_THAT(registry.fontStretch.get(), Optional(static_cast<int>(FontStretch::Condensed)));
  }
}

TEST(PropertyRegistry, WhiteSpaceKeywordsAndInvalidDeclarations) {
  const std::pair<const char*, WhiteSpace> cases[] = {{"normal", WhiteSpace::Normal},
                                                      {"pre", WhiteSpace::Pre},
                                                      {"nowrap", WhiteSpace::Nowrap},
                                                      {"pre-wrap", WhiteSpace::PreWrap},
                                                      {"break-spaces", WhiteSpace::BreakSpaces},
                                                      {"pre-line", WhiteSpace::PreLine}};
  for (const auto& [keyword, value] : cases) {
    SCOPED_TRACE(keyword);
    PropertyRegistry properties;
    EXPECT_THAT(properties.parsePresentationAttribute("white-space", keyword), ParseResultIs(true));
    EXPECT_THAT(properties.whiteSpace.get(), Optional(value));
    EXPECT_THAT(properties.unparsedProperties, testing::IsEmpty());
  }
  EXPECT_EQ(PropertyRegistry::isPresentationAttributeInherited("white-space"), true);
  PropertyRegistry properties;
  properties.parseStyle("white-space: PrE-WrAp");
  EXPECT_THAT(properties.whiteSpace.get(), Optional(WhiteSpace::PreWrap));
  EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::Preserve));
  for (const char* invalid : {"preserve", "normal pre", "1", "pre-wrap extra"}) {
    properties.parseStyle(std::string("white-space:") + invalid);
    EXPECT_THAT(properties.whiteSpace.get(), Optional(WhiteSpace::PreWrap));
    EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::Preserve));
  }
}

TEST(PropertyRegistry, WhiteSpaceCollapseKeywordsAndShorthandInteraction) {
  EXPECT_THAT(PropertyRegistry::keywordValues("white-space-collapse"),
              testing::Contains("preserve-breaks"));
  EXPECT_EQ(PropertyRegistry::isPresentationAttributeName("white-space-collapse"), false);
  const std::pair<const char*, WhiteSpaceCollapse> cases[] = {
      {"collapse", WhiteSpaceCollapse::Collapse},
      {"discard", WhiteSpaceCollapse::Discard},
      {"preserve", WhiteSpaceCollapse::Preserve},
      {"preserve-breaks", WhiteSpaceCollapse::PreserveBreaks},
      {"preserve-spaces", WhiteSpaceCollapse::PreserveSpaces},
      {"break-spaces", WhiteSpaceCollapse::BreakSpaces},
  };
  for (const auto& [keyword, expected] : cases) {
    SCOPED_TRACE(keyword);
    PropertyRegistry properties;
    properties.parseStyle(std::string("white-space-collapse: ") + keyword);
    EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(expected));
  }

  PropertyRegistry properties;
  properties.parseStyle("white-space: pre-line");
  EXPECT_THAT(properties.whiteSpace.get(), Optional(WhiteSpace::PreLine));
  EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::PreserveBreaks));
  properties.parseStyle("white-space-collapse: discard");
  EXPECT_THAT(properties.whiteSpace.get(), Optional(WhiteSpace::PreLine));
  EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::Discard));
  for (const char* invalid : {"normal", "preserve wrap", "1"}) {
    SCOPED_TRACE(invalid);
    properties.parseStyle(std::string("white-space-collapse: ") + invalid);
    EXPECT_THAT(properties.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::Discard));
  }
  properties.parseStyle("white-space: initial !important");
  EXPECT_EQ(properties.whiteSpace.state, PropertyState::ExplicitInitial);
  EXPECT_EQ(properties.whiteSpaceCollapse.state, PropertyState::ExplicitInitial);
  properties.parseStyle("white-space: inherit !important");
  EXPECT_EQ(properties.whiteSpace.state, PropertyState::Inherit);
  EXPECT_EQ(properties.whiteSpaceCollapse.state, PropertyState::Inherit);
  properties.parseStyle("white-space: unset !important");
  EXPECT_EQ(properties.whiteSpace.state, PropertyState::ExplicitUnset);
  EXPECT_EQ(properties.whiteSpaceCollapse.state, PropertyState::ExplicitUnset);

  properties.parseStyle("white-space-collapse: preserve-spaces !important");
  const PropertyRegistry child = PropertyRegistry().inheritFrom(properties);
  EXPECT_THAT(child.whiteSpaceCollapse.get(), Optional(WhiteSpaceCollapse::PreserveSpaces));
}

TEST(PropertyRegistry, ClipPropertyGrammar) {
  EXPECT_THAT(PropertyRegistry::keywordValues("clip"), testing::ElementsAre("auto"));
  EXPECT_EQ(PropertyRegistry::isPresentationAttributeName("clip"), false);
  PropertyRegistry properties;
  EXPECT_THAT(properties.clip.get(), Optional(ClipRect{}));

  properties.parseStyle("clip: rect(1px, auto, -2.5em, 0)");
  const auto rect = properties.clip.get();
  ASSERT_TRUE(rect.has_value());
  EXPECT_FALSE(rect->isAuto);
  EXPECT_THAT(rect->top, Optional(LengthValueIs(1, Lengthd::Unit::Px)));
  EXPECT_THAT(rect->right, Eq(std::nullopt));
  EXPECT_THAT(rect->bottom, Optional(LengthValueIs(-2.5, Lengthd::Unit::Em)));
  EXPECT_THAT(rect->left, Optional(LengthValueIs(0, Lengthd::Unit::None)));

  properties.parseStyle("clip: rect(2px 4px 6px 8px)");
  ASSERT_TRUE(properties.clip.get().has_value());
  EXPECT_FALSE(properties.clip.get()->isAuto);
  EXPECT_THAT(properties.clip.get()->left, Optional(LengthValueIs(8, Lengthd::Unit::Px)));

  const auto valid = properties.clip.get();
  for (const char* invalid :
       {"none", "rect(1px, 2px, 3px)", "rect(1px, 2px, 3px, 4px, 5px)", "rect(1px, 2px 3px, 4px)",
        "rect(1px 2px, 3px, 4px)", "rect(1%, 2px, 3px, 4px)", "rect(1, 2px, 3px, 4px)",
        "rect(calc(1px + 2deg), 2px, 3px, 4px)", "inset(1px)", "auto extra",
        "rect(1px, 2px, 3px, 4px,)"}) {
    SCOPED_TRACE(invalid);
    properties.parseStyle(std::string("clip: ") + invalid);
    EXPECT_THAT(properties.clip.get(), Eq(valid));
  }
  const PropertyRegistry child = PropertyRegistry().inheritFrom(properties);
  EXPECT_THAT(child.clip.get(), Optional(ClipRect{}));
  properties.parseStyle("clip: AUTO");
  EXPECT_THAT(properties.clip.get(), Optional(ClipRect{}));
}

TEST(PropertyRegistry, ClipDeferredMathBytesAreCharged) {
  PropertyRegistry plain;
  plain.parseStyle("clip: rect(1px, 2px, 3px, 4px)");
  EXPECT_THAT(plain.complexPropertyBytes(), Eq(0u));

  const char* sideValues[] = {
      "rect(calc(1px + 1em), 2px, 3px, 4px)",
      "rect(1px, calc(2px + 1em), 3px, 4px)",
      "rect(1px, 2px, calc(3px + 1em), 4px)",
      "rect(1px, 2px, 3px, calc(4px + 1em))",
  };
  for (const char* value : sideValues) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("clip: ") + value);
    const std::optional<ClipRect> rect = registry.clip.get();
    ASSERT_TRUE(rect.has_value());
    std::size_t expected = 0;
    for (const std::optional<Lengthd>* side :
         {&rect->top, &rect->right, &rect->bottom, &rect->left}) {
      if (side->has_value() && (*side)->mathExpr) {
        expected += (*side)->mathExpr->allocatedBytes();
      }
    }
    EXPECT_THAT(expected, testing::Gt(0u));
    EXPECT_THAT(registry.complexPropertyBytes(), Eq(expected));
  }
}

/// Donner supports only the part of `font-variant` that `font-variant-caps` sets.
TEST(PropertyRegistry, FontVariantCapsSharesTheValueOfFontVariant) {
  const std::pair<std::string_view, FontVariant> cases[] = {
      {"font-variant-caps: small-caps", FontVariant::SmallCaps},
      {"font-variant-caps: Small-Caps", FontVariant::SmallCaps},
      {"font-variant: small-caps; font-variant-caps: normal", FontVariant::Normal},
      {"font-variant-caps: small-caps; font-variant: normal", FontVariant::Normal},
      {"font-variant-caps: small-caps; font: 10px serif", FontVariant::Normal},
      {"font-variant-caps: small-caps !important; font-variant: normal", FontVariant::SmallCaps},
      {"font-variant: small-caps; font-variant-caps: initial", FontVariant::Normal},
  };
  for (const auto& [style, expected] : cases) {
    PropertyRegistry registry;
    registry.parseStyle(style);
    EXPECT_THAT(registry.fontVariant.get(), Optional(expected)) << style;
  }

  PropertyRegistry parent;
  parent.parseStyle("font-variant-caps: small-caps");
  EXPECT_THAT(PropertyRegistry().inheritFrom(parent).fontVariant.get(),
              Optional(FontVariant::SmallCaps));
}

/// `\@supports` must not promise a capital form that Donner cannot draw.
TEST(PropertyRegistry, FontVariantCapsRejectsFormsThatAreNotDrawn) {
  EXPECT_THAT(PropertyRegistry::propertyNames(), Contains(std::string_view("font-variant-caps")));
  EXPECT_THAT(PropertyRegistry::keywordValues("font-variant-caps"),
              testing::ElementsAre("normal", "small-caps"));
  for (const std::string_view value : {"all-small-caps", "petite-caps", "all-petite-caps",
                                       "unicase", "titling-caps", "none", "small-caps normal"}) {
    PropertyRegistry registry;
    registry.parseStyle("font-variant: small-caps; font-variant-caps: " + std::string(value));
    EXPECT_THAT(registry.fontVariant.get(), Optional(FontVariant::SmallCaps)) << value;
  }
}

/// SVG 2 has a presentation attribute only for `font-variant`.
TEST(PropertyRegistry, FontVariantCapsIsNotAPresentationAttribute) {
  PropertyRegistry registry;
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("font-variant-caps"));
  EXPECT_THAT(registry.parsePresentationAttribute("font-variant-caps", "small-caps"),
              ParseResultIs(false));
  EXPECT_FALSE(registry.fontVariant.isSpecified());
}

TEST(PropertyRegistry, OverflowWrapKeywordsShareTheWordWrapAliasCascadeSlot) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.overflowWrap.get(), Optional(OverflowWrap::Normal));
  const std::pair<const char*, OverflowWrap> cases[] = {{"NoRmAl", OverflowWrap::Normal},
                                                        {"BrEaK-WoRd", OverflowWrap::BreakWord},
                                                        {"AnYwHeRe", OverflowWrap::Anywhere}};
  for (const auto& [keyword, value] : cases) {
    SCOPED_TRACE(keyword);
    for (const char* name : {"overflow-wrap", "word-wrap"}) {
      SCOPED_TRACE(name);
      properties.parseStyle(std::string(name) + ":" + keyword);
      EXPECT_THAT(properties.overflowWrap.get(), Optional(value));
      EXPECT_THAT(properties.parsePresentationAttribute(name, keyword), ParseResultIs(false));
    }
  }
  EXPECT_THAT(properties.numPropertiesSet(), Eq(1));
  properties.parseStyle("overflow-wrap:anywhere!important;word-wrap:normal");
  EXPECT_THAT(properties.overflowWrap.get(), Optional(OverflowWrap::Anywhere));
}

TEST(PropertyRegistry, OverflowWrapInvalidValuesAndInheritance) {
  PropertyRegistry parent;
  parent.parseStyle("word-wrap:break-word");
  EXPECT_THAT(PropertyRegistry().inheritFrom(parent).overflowWrap.get(),
              Optional(OverflowWrap::BreakWord));
  PropertyRegistry child;
  for (const char* value : {"normal anywhere", "break-all", "1", "auto", "anywhere extra"}) {
    SCOPED_TRACE(value);
    child.parseStyle(std::string("overflow-wrap:") + value);
    EXPECT_THAT(child.inheritFrom(parent).overflowWrap.get(), Optional(OverflowWrap::BreakWord));
  }
  child.parseStyle("word-wrap:initial");
  EXPECT_THAT(child.inheritFrom(parent).overflowWrap.get(), Optional(OverflowWrap::Normal));
  child.parseStyle("overflow-wrap:unset");
  EXPECT_THAT(child.inheritFrom(parent).overflowWrap.get(), Optional(OverflowWrap::BreakWord));
}

TEST(PropertyRegistry, TextTransformSupportedSubsetRejectsUnsupportedOperations) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textTransform.get(), Optional(TextTransform::None));
  EXPECT_THAT(properties.parsePresentationAttribute("text-transform", "full-width"),
              ParseResultIs(false));
  EXPECT_THAT(PropertyRegistry::isPresentationAttributeName("text-transform"), Eq(false));
  properties.parseStyle("text-transform: FULL-WIDTH");
  EXPECT_THAT(properties.textTransform.get(), Optional(TextTransform::FullWidth));
  for (const char* invalid : {"uppercase", "lowercase", "capitalize", "full-size-kana",
                              "full-width uppercase", "none full-width", "1", ""}) {
    SCOPED_TRACE(invalid);
    properties.parseStyle(std::string("text-transform:") + invalid);
    EXPECT_THAT(properties.textTransform.get(), Optional(TextTransform::FullWidth));
  }
  properties.parseStyle("text-transform: NoNe");
  EXPECT_THAT(properties.textTransform.get(), Optional(TextTransform::None));
}

TEST(PropertyRegistry, SmallCapsSynthesisParsesAndInherits) {
  PropertyRegistry parent;
  parent.parseStyle("font-synthesis-small-caps: NoNe");
  EXPECT_THAT(parent.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::None));
  const auto inherited = PropertyRegistry().inheritFrom(parent);
  EXPECT_THAT(inherited.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::None));
  PropertyRegistry initial;
  initial.parseStyle("font-synthesis-small-caps: initial");
  EXPECT_THAT(initial.inheritFrom(parent).fontSynthesisSmallCaps.get(),
              Optional(FontSynthesisSmallCaps::Auto));
  PropertyRegistry unset;
  unset.parseStyle("font-synthesis-small-caps: unset");
  EXPECT_THAT(unset.inheritFrom(parent).fontSynthesisSmallCaps.get(),
              Optional(FontSynthesisSmallCaps::None));
}

TEST(PropertyRegistry, SmallCapsSynthesisRejectsInvalidValuesWithoutMutation) {
  for (const char* value : {"normal", "small-caps", "0", "none auto", "none,auto", "\"none\""}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("font-synthesis-small-caps: none");
    registry.parseStyle(std::string("font-synthesis-small-caps: ") + value);
    EXPECT_THAT(registry.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::None));
  }
}

TEST(PropertyRegistry, SmallCapsSynthesisCascadesIndependentlyOfFontShorthand) {
  PropertyRegistry registry;
  registry.parseStyle(
      "font-synthesis-small-caps: none !important; "
      "font-synthesis-small-caps: auto; font: 20px serif");
  EXPECT_THAT(registry.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::None));
}

TEST(PropertyRegistry, TextIndentSupportedScalarGrammarAndPresentationBoundary) {
  PropertyRegistry properties;
  EXPECT_THAT(properties.textIndent.get(), Optional(LengthValueIs(0, Lengthd::Unit::Px)));
  EXPECT_FALSE(PropertyRegistry::isPresentationAttributeName("text-indent"));
  EXPECT_THAT(properties.parsePresentationAttribute("text-indent", "10px"), ParseResultIs(false));
  const std::pair<const char*, Lengthd> cases[] = {{"0", Lengthd(0)},
                                                   {"-12px", Lengthd(-12, Lengthd::Unit::Px)},
                                                   {"25%", Lengthd(25, Lengthd::Unit::Percent)},
                                                   {"2em", Lengthd(2, Lengthd::Unit::Em)},
                                                   {"1cm", Lengthd(1, Lengthd::Unit::Cm)}};
  for (const auto& [text, expected] : cases) {
    SCOPED_TRACE(text);
    properties.parseStyle(std::string("text-indent:") + text);
    EXPECT_THAT(properties.textIndent.get(),
                Optional(LengthValueIs(expected.value, expected.unit)));
  }
}

TEST(PropertyRegistry, TextIndentRejectsUnsupportedFlagsAndNonfiniteValues) {
  for (const char* text :
       {"10", "1unknown", "10px hanging", "10px each-line", "calc()", "calc(1px + 2deg)", "auto"}) {
    SCOPED_TRACE(text);
    PropertyRegistry properties;
    properties.parseStyle("text-indent:7px");
    properties.parseStyle(std::string("text-indent:") + text);
    EXPECT_THAT(properties.textIndent.get(), Optional(LengthValueIs(7, Lengthd::Unit::Px)));
  }
  for (const char* text :
       {"1ex", "1ch", "1rem", "1vw", "1vh", "1vmin", "1vmax", "1e999px", "calc(1px + 2%)"}) {
    SCOPED_TRACE(text);
    PropertyRegistry properties;
    properties.parseStyle(std::string("text-indent:") + text);
    EXPECT_TRUE(properties.textIndent.isSpecified());
  }
}

TEST(PropertyRegistry, TextIndentAbsoluteLengthComputesToPixels) {
  PropertyRegistry properties;
  properties.parseStyle("text-indent:1in");
  properties.resolveFontSize(12);
  EXPECT_THAT(properties.textIndent.get(), Optional(LengthValueIs(96, Lengthd::Unit::Px)));
}

TEST(PropertyRegistry, TextIndentEmComputesBeforeInheritanceAndLeavesPercentUnresolved) {
  PropertyRegistry parent;
  parent.parseStyle("font-size:10px;text-indent:2em");
  parent.resolveFontSize(12);
  EXPECT_THAT(parent.textIndent.get(), Optional(LengthValueIs(20, Lengthd::Unit::Px)));
  PropertyRegistry child;
  child.parseStyle("font-size:20px");
  auto computed = child.inheritFrom(parent);
  computed.resolveFontSize(10);
  EXPECT_THAT(computed.textIndent.get(), Optional(LengthValueIs(20, Lengthd::Unit::Px)));
  child.parseStyle("text-indent:10%");
  child.resolveFontSize(10);
  EXPECT_THAT(child.textIndent.get(), Optional(LengthValueIs(10, Lengthd::Unit::Percent)));
}

TEST(PropertyRegistry, TextIndentUnresolvedCssWideComputesConcreteInitialValue) {
  for (const char* keyword : {"inherit", "unset"}) {
    SCOPED_TRACE(keyword);
    PropertyRegistry properties;
    properties.parseStyle(std::string("text-indent:") + keyword);
    properties.resolveFontSize(12);
    ASSERT_EQ(properties.textIndent.state, PropertyState::Set);
    EXPECT_THAT(properties.textIndent.get(), Optional(LengthValueIs(0, Lengthd::Unit::Px)));
    const auto descendant = PropertyRegistry().inheritFrom(properties);
    EXPECT_THAT(descendant.textIndent.get(), Optional(LengthValueIs(0, Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, StyleSynthesisParsesAndInherits) {
  PropertyRegistry parent;
  parent.parseStyle("font-synthesis-style: ObLiQuE-OnLy");
  EXPECT_THAT(parent.fontSynthesisStyle.get(), Optional(FontSynthesisStyle::ObliqueOnly));
  EXPECT_THAT(PropertyRegistry().inheritFrom(parent).fontSynthesisStyle.get(),
              Optional(FontSynthesisStyle::ObliqueOnly));
  for (const auto& [keyword, expected] : {std::pair{"initial", FontSynthesisStyle::Auto},
                                          {"unset", FontSynthesisStyle::ObliqueOnly},
                                          {"inherit", FontSynthesisStyle::ObliqueOnly}}) {
    SCOPED_TRACE(keyword);
    PropertyRegistry child;
    child.parseStyle(std::string("font-synthesis-style:") + keyword);
    EXPECT_THAT(child.inheritFrom(parent).fontSynthesisStyle.get(), Optional(expected));
  }
}

TEST(PropertyRegistry, StyleSynthesisRejectsInvalidValuesWithoutMutation) {
  for (const char* value :
       {"normal", "style", "weight", "0", "none auto", "none,auto", "\"none\""}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle("font-synthesis-style:none");
    registry.parseStyle(std::string("font-synthesis-style:") + value);
    EXPECT_THAT(registry.fontSynthesisStyle.get(), Optional(FontSynthesisStyle::None));
  }
}

TEST(PropertyRegistry, StyleSynthesisCascadesIndependentlyOfFontAndSmallCaps) {
  PropertyRegistry registry;
  registry.parseStyle(
      "font-synthesis-style:none!important;font-synthesis-style:auto;"
      "font:italic 20px serif;font-synthesis-small-caps:auto");
  EXPECT_THAT(registry.fontSynthesisStyle.get(), Optional(FontSynthesisStyle::None));
  EXPECT_THAT(registry.fontSynthesisSmallCaps.get(), Optional(FontSynthesisSmallCaps::Auto));
  EXPECT_THAT(registry.fontStyle.get(), Optional(FontStyle::Italic));
}

TEST(PropertyRegistry, StyleSynthesisIsNotAnSvgPresentationAttribute) {
  EXPECT_THAT(PropertyRegistry::isPresentationAttributeName("font-synthesis-style"), Eq(false));
}

TEST(PropertyRegistry, ParsesDirectionAndUnicodeBidi) {
  {
    const std::pair<const char*, Direction> cases[] = {
        {"ltr", Direction::Ltr},
        {"rtl", Direction::Rtl},
        {"RTL", Direction::Rtl},
    };
    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("direction: ") + value);
      EXPECT_THAT(registry.direction.get(), Optional(expected));
    }
    PropertyRegistry invalid;
    invalid.parseStyle("direction: up");
    EXPECT_THAT(invalid.direction.get(), Optional(Direction::Ltr)) << "invalid keeps the initial";
  }

  {
    const std::pair<const char*, UnicodeBidi> cases[] = {
        {"normal", UnicodeBidi::Normal},
        {"embed", UnicodeBidi::Embed},
        {"isolate", UnicodeBidi::Isolate},
        {"bidi-override", UnicodeBidi::BidiOverride},
        {"isolate-override", UnicodeBidi::IsolateOverride},
        {"plaintext", UnicodeBidi::Plaintext},
    };
    for (const auto& [value, expected] : cases) {
      PropertyRegistry registry;
      registry.parseStyle(std::string("unicode-bidi: ") + value);
      EXPECT_THAT(registry.unicodeBidi.get(), Optional(expected));
    }
    PropertyRegistry invalid;
    invalid.parseStyle("unicode-bidi: override");
    EXPECT_THAT(invalid.unicodeBidi.get(), Optional(UnicodeBidi::Normal));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("line-height: normal");
    EXPECT_THAT(registry.lineHeight.get(), Optional(LineHeight::Normal()));

    registry.parseStyle("line-height: 1.5");
    EXPECT_THAT(registry.lineHeight.get(), Optional(LineHeight::Number(1.5)));

    // Per SVG 2 §6.5, `line-height` is a CSS-only property and not an XML presentation attribute.
    PropertyRegistry pres;
    auto presResult = pres.parsePresentationAttribute("line-height", "1.25");
    ASSERT_THAT(presResult, NoParseError());
    EXPECT_FALSE(presResult.result());
    EXPECT_THAT(pres.lineHeight.get(), Optional(LineHeight::Normal()));

    // Length & percentage & math expressions.
    registry.parseStyle("font-size: 16px; line-height: 125%");
    registry.resolveFontSize(16.0, 16.0);
    EXPECT_THAT(registry.lineHeight.get(),
                Optional(LineHeight::Length(Lengthd(20, Lengthd::Unit::Px))));

    registry.parseStyle("font-size: 16px; line-height: calc(1em + 4px)");
    registry.resolveFontSize(16.0, 16.0);
    EXPECT_THAT(registry.lineHeight.get(),
                Optional(LineHeight::Length(Lengthd(20, Lengthd::Unit::Px))));

    // Root `rem` in line-height and text-indent resolves against the root's own resolved font-size.
    PropertyRegistry rootReg;
    rootReg.parseStyle("font-size: 24px; line-height: 1rem; text-indent: 2rem");
    rootReg.resolveFontSize(/*parentFontSizePx=*/12.0, /*rootFontSizePx=*/12.0, Box2d(),
                            /*isRootElement=*/true);
    EXPECT_THAT(rootReg.fontSize.get(), Optional(Lengthd(24, Lengthd::Unit::Px)));
    EXPECT_THAT(rootReg.lineHeight.get(),
                Optional(LineHeight::Length(Lengthd(24, Lengthd::Unit::Px))));
    EXPECT_THAT(rootReg.textIndent.get(), Optional(Lengthd(48, Lengthd::Unit::Px)));

    // Inherited length line-height and text-indent track ancestorHops while equal local
    // declarations stay at 0.
    PropertyRegistry parentReg;
    parentReg.parseStyle("font-size: 10px; line-height: 2ex; text-indent: 2ex");
    parentReg.resolveFontSize(12.0, 12.0);
    EXPECT_THAT(
        parentReg.lineHeight.get(),
        Optional(testing::AllOf(testing::Eq(LineHeight::Length(Lengthd(2, Lengthd::Unit::Ex))),
                                testing::Field(&LineHeight::ancestorHops, 0u))));
    EXPECT_EQ(parentReg.textIndentAncestorHops, 0u);

    PropertyRegistry inheritedChild = PropertyRegistry().inheritFrom(parentReg);
    inheritedChild.parseStyle("font-size: 30px");
    inheritedChild.resolveFontSize(10.0, 12.0);
    EXPECT_THAT(
        inheritedChild.lineHeight.get(),
        Optional(testing::AllOf(testing::Eq(LineHeight::Length(Lengthd(2, Lengthd::Unit::Ex))),
                                testing::Field(&LineHeight::ancestorHops, 1u))));
    EXPECT_EQ(inheritedChild.textIndentAncestorHops, 1u);

    PropertyRegistry localChild;
    localChild.parseStyle("font-size: 30px; line-height: 2ex; text-indent: 2ex");
    localChild.inherit(parentReg);
    localChild.resolveFontSize(10.0, 12.0);
    EXPECT_THAT(
        localChild.lineHeight.get(),
        Optional(testing::AllOf(testing::Eq(LineHeight::Length(Lengthd(2, Lengthd::Unit::Ex))),
                                testing::Field(&LineHeight::ancestorHops, 0u))));
    EXPECT_EQ(localChild.textIndentAncestorHops, 0u);

    // Zero line-height is valid and preserved.
    registry.parseStyle("line-height: 0");
    EXPECT_THAT(registry.lineHeight.get(), Optional(LineHeight::Number(0.0)));

    // Font shorthand sets / resets line-height.
    registry.parseStyle("font: 16px/20px sans-serif");
    EXPECT_THAT(registry.lineHeight.get(),
                Optional(LineHeight::Length(Lengthd(20, Lengthd::Unit::Px))));

    registry.parseStyle("font: 16px sans-serif");
    EXPECT_THAT(registry.lineHeight.get(), Optional(LineHeight::Normal()));

    // `font-size` with `lh` / `rlh` resolves against parent and root line-heights.
    PropertyRegistry lhFont;
    lhFont.parseStyle("font-size: calc(1lh + 1px)");
    lhFont.resolveFontSize(/*parentFontSizePx=*/10.0, /*rootFontSizePx=*/12.0, Box2d(),
                           /*isRootElement=*/false, /*parentLineHeightPx=*/30.0,
                           /*rootLineHeightPx=*/24.0);
    EXPECT_THAT(lhFont.fontSize.get(), Optional(Lengthd(31, Lengthd::Unit::Px)));

    PropertyRegistry rlhFont;
    rlhFont.parseStyle("font-size: 1rlh");
    rlhFont.resolveFontSize(/*parentFontSizePx=*/10.0, /*rootFontSizePx=*/12.0, Box2d(),
                            /*isRootElement=*/false, /*parentLineHeightPx=*/30.0,
                            /*rootLineHeightPx=*/24.0);
    EXPECT_THAT(rlhFont.fontSize.get(), Optional(Lengthd(24, Lengthd::Unit::Px)));
  }

  {
    // Math functions in opacity, stroke-miterlimit, font-weight, filter.
    PropertyRegistry registry;
    registry.parseStyle(
        "opacity: calc(25% * 2); stroke-miterlimit: calc(2 + 3); font-weight: calc(300 + 400); "
        "filter: blur(calc(2px + 3px)) hue-rotate(calc(45deg * 2)) brightness(calc(50% * 3))");
    EXPECT_THAT(registry.opacity.get(), Optional(testing::DoubleNear(0.5, 1e-6)));
    EXPECT_THAT(registry.strokeMiterlimit.get(), Optional(testing::DoubleNear(5.0, 1e-6)));
    EXPECT_THAT(registry.fontWeight.get(), Optional(700));
    EXPECT_THAT(registry.filter.get(),
                Optional(testing::ElementsAre(
                    FilterEffect(FilterEffect::Blur(Lengthd(5, Lengthd::Unit::Px),
                                                    Lengthd(5, Lengthd::Unit::Px))),
                    FilterEffect(FilterEffect::HueRotate(90.0)),
                    FilterEffect(FilterEffect::Brightness(1.5)))));
  }

  {
    // Declaring-element rem and % binding in font-size, line-height, and text-indent math.
    PropertyRegistry registry;
    registry.parseStyle(
        "font-size: calc(1rem + 50%); line-height: calc(1rem + 50%); "
        "text-indent: calc(2rem + 4px)");
    // parentFontSize = 20px, rootFontSize = 10px ->
    // font-size = 10 + 10 = 20px; line-height = 10 + 10 = 20px; text-indent = 20 + 4 = 24px.
    registry.resolveFontSize(/*parentFontSizePx=*/20.0, /*rootFontSizePx=*/10.0);
    EXPECT_THAT(registry.fontSize.get(), Optional(LengthValueIs(20.0, Lengthd::Unit::Px)));
    EXPECT_THAT(registry.lineHeight.get(),
                Optional(LineHeight::Length(Lengthd(20.0, Lengthd::Unit::Px))));
    EXPECT_THAT(registry.textIndent.get(), Optional(LengthValueIs(24.0, Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, StrokeWidthRejectsNegativeValues) {
  for (const std::string_view invalid : {"-20", "-5px", "-10%", "-0.5em"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("stroke-width: ") + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid stroke-width")));
    EXPECT_FALSE(registry.strokeWidth.isSpecified());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-width: 0");
    EXPECT_THAT(registry.strokeWidth.get(), Optional(Lengthd(0, Lengthd::Unit::None)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-width: calc(-10px)");
    EXPECT_TRUE(registry.strokeWidth.isSpecified());
    EXPECT_THAT(registry.strokeWidth.get(), Optional(Lengthd(0, Lengthd::Unit::Px)));
  }
}

TEST(PropertyRegistry, StrokeMiterlimitRejectsNegativeValues) {
  for (const std::string_view invalid : {"-2", "-0.5"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("stroke-miterlimit: ") + std::string(invalid))
            .at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid stroke-miterlimit")));
    EXPECT_FALSE(registry.strokeMiterlimit.isSpecified());
  }

  for (const double valid : {0.0, 0.5, 1.0}) {
    SCOPED_TRACE(valid);
    PropertyRegistry registry;
    registry.parseStyle("stroke-miterlimit: " + std::to_string(valid));
    EXPECT_THAT(registry.strokeMiterlimit.get(), Optional(testing::DoubleNear(valid, 1e-6)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-miterlimit: calc(-2)");
    EXPECT_TRUE(registry.strokeMiterlimit.isSpecified());
    EXPECT_THAT(registry.strokeMiterlimit.get(), Optional(testing::DoubleNear(0.0, 1e-6)));
  }
}

TEST(PropertyRegistry, PathLengthProperty) {
  {
    PropertyRegistry registry;
    EXPECT_FALSE(registry.pathLength.isSpecified());
    EXPECT_EQ(registry.pathLength.get(), std::nullopt);
  }

  for (const std::string_view invalid :
       {"100", "-1", "-1px", "50%", "calc(25 * 2)", "calc(50% + 1px)", "auto", "10px 10px"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("path-length: ") + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid path-length")));
    EXPECT_FALSE(registry.pathLength.isSpecified());
  }

  const auto pathLengthOf = [](std::string_view value) {
    PropertyRegistry registry;
    registry.parseStyle(std::string("path-length: ") + std::string(value));
    return registry.pathLength.get();
  };
  // Zero is the only length that needs no unit.
  EXPECT_THAT(pathLengthOf("0"), Optional(testing::Field(&Lengthd::value, Eq(0.0))));
  EXPECT_THAT(pathLengthOf("0px"), Optional(Eq(Lengthd(0, Lengthd::Unit::Px))));
  EXPECT_THAT(pathLengthOf("100px"), Optional(Eq(Lengthd(100, Lengthd::Unit::Px))));
  EXPECT_THAT(pathLengthOf("1.5em"), Optional(Eq(Lengthd(1.5, Lengthd::Unit::Em))));
  const auto pixelsOf = [&](std::string_view value) {
    return pathLengthOf(value)->toPixels(Box2d(), FontMetrics());
  };
  EXPECT_THAT(pixelsOf("calc(25 * 2px)"), testing::DoubleEq(50.0));
  EXPECT_THAT(pixelsOf("calc(-1px)"), testing::DoubleEq(0.0));

  {
    // `path-length: none` overrides a prior length.
    PropertyRegistry registry;
    registry.parseStyle("path-length: 100px; path-length: none");
    EXPECT_TRUE(registry.pathLength.isSpecified());
    EXPECT_THAT(registry.pathLength.get(), Eq(std::nullopt));
  }

  // `path-length` is not inherited by default.
  {
    PropertyRegistry parent;
    parent.parseStyle("path-length: 50px");
    PropertyRegistry child;
    const PropertyRegistry resolved = child.inheritFrom(parent);
    EXPECT_EQ(resolved.pathLength.get(), std::nullopt);
  }
}

TEST(PropertyRegistry, StrokeDasharrayRejectsNegativeEntries) {
  for (const std::string_view invalid : {"-5", "10 -5", "10, -2px", "10 -10%", "-0.5em 4"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute(std::string("stroke-dasharray: ") + std::string(invalid))
            .at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid stroke-dasharray")));
    EXPECT_FALSE(registry.strokeDasharray.isSpecified());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: calc(-5px) 4px");
    ASSERT_TRUE(registry.strokeDasharray.isSpecified());
    EXPECT_THAT(*registry.strokeDasharray.getStoredValue(),
                StrokeDasharrayIs(std::vector<Lengthd>{Lengthd(0, Lengthd::Unit::Px),
                                                       Lengthd(4, Lengthd::Unit::Px)}));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: 0 5px, 10%");
    ASSERT_TRUE(registry.strokeDasharray.isSpecified());
    EXPECT_THAT(*registry.strokeDasharray.getStoredValue(),
                StrokeDasharrayIs(std::vector<Lengthd>{Lengthd(0, Lengthd::Unit::None),
                                                       Lengthd(5, Lengthd::Unit::Px),
                                                       Lengthd(10, Lengthd::Unit::Percent)}));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: none");
    EXPECT_TRUE(registry.strokeDasharray.isSpecified());
    EXPECT_THAT(registry.strokeDasharray.get(), Optional(testing::IsEmpty()));
  }
}

TEST(PropertyRegistry, ComplexPropertyBytesChargesAllMaskLonghandVectors) {
  auto makeRepeated = [](std::string_view item, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
      if (i > 0) {
        out += ", ";
      }
      out += item;
    }
    return out;
  };

  {
    PropertyRegistry registry;
    registry.parseStyle("mask-size: " + makeRepeated("10px 20px", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskSize));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-size: " + makeRepeated("calc(10px + 20%) calc(5px + 10%)", 4));
    PropertyRegistry plain;
    plain.parseStyle("mask-size: " + makeRepeated("10px 5px", 4));
    EXPECT_GT(registry.complexPropertyBytes(), plain.complexPropertyBytes());
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-position: " + makeRepeated("10px 20px", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskPosition));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-repeat: " + makeRepeated("repeat-x", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskRepeat));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-clip: " + makeRepeated("fill-box", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskGeometryBox));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-origin: " + makeRepeated("view-box", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskGeometryBox));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-composite: " + makeRepeated("exclude", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskComposite));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-mode: " + makeRepeated("alpha", 64));
    EXPECT_GE(registry.complexPropertyBytes(), 64u * sizeof(MaskMode));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("mask-image: " + makeRepeated("url(#mask_long_identifier_name)", 64));
    const std::size_t hrefBytes = std::string_view("#mask_long_identifier_name").size();
    EXPECT_GE(registry.complexPropertyBytes(), 64u * (sizeof(MaskImageSource) + hrefBytes));
  }
}

TEST(PropertyRegistry, MaskPositionCenterInfersAxisFromExplicitEdge) {
  const MaskPosition expectedRightCenter{
      RadialClipPath::Position{Lengthd(10.0, Lengthd::Unit::Px), true},
      RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false},
  };
  const MaskPosition expectedCenterBottom{
      RadialClipPath::Position{Lengthd(50.0, Lengthd::Unit::Percent), false},
      RadialClipPath::Position{Lengthd(5.0, Lengthd::Unit::Px), true},
  };

  for (std::string_view value : {"center right 10px", "right 10px center"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("mask-position: ") + std::string(value));
    EXPECT_THAT(registry.maskPosition.get(), Optional(testing::ElementsAre(expectedRightCenter)));
  }

  for (std::string_view value : {"center bottom 5px", "bottom 5px center"}) {
    SCOPED_TRACE(value);
    PropertyRegistry registry;
    registry.parseStyle(std::string("mask-position: ") + std::string(value));
    EXPECT_THAT(registry.maskPosition.get(), Optional(testing::ElementsAre(expectedCenterBottom)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("mask: url(#m) center right 10px");
    EXPECT_THAT(registry.maskImage.get(),
                Optional(testing::ElementsAre(MaskImageSource(Reference("#m")))));
    EXPECT_THAT(registry.maskPosition.get(), Optional(testing::ElementsAre(expectedRightCenter)));
  }

  for (std::string_view invalid :
       {"center center 10px", "center left top", "center 10px right", "left 10px right 20px"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration decl =
        css::CSS::ParseStyleAttribute(std::string("mask-position: ") + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(decl, Specificity::Override()), testing::Ne(std::nullopt));
  }
}

TEST(PropertyRegistry, BackdropFilterIsRejectedAsUnknownProperty) {
  PropertyRegistry registry;
  const css::Declaration declaration =
      css::CSS::ParseStyleAttribute("backdrop-filter: blur(4px)").at(0);
  const auto error = registry.parseProperty(declaration, Specificity());
  EXPECT_THAT(error, testing::Optional(testing::Field(&ParseDiagnostic::reason,
                                                      testing::HasSubstr("backdrop-filter"))));
}

TEST(PropertyRegistry, ClipPathAcceptsGeometryBoxAloneAndRejectsDuplicateBoxes) {
  for (const auto& [keyword, expectedBox] :
       std::vector<std::pair<std::string_view, RadialClipPath::Box>>{
           {"fill-box", RadialClipPath::Box::Fill},
           {"padding-box", RadialClipPath::Box::Fill},
           {"content-box", RadialClipPath::Box::Fill},
           {"stroke-box", RadialClipPath::Box::Stroke},
           {"border-box", RadialClipPath::Box::Stroke},
           {"margin-box", RadialClipPath::Box::Stroke},
           {"view-box", RadialClipPath::Box::View},
       }) {
    SCOPED_TRACE(keyword);
    PropertyRegistry registry;
    registry.parseStyle(std::string("clip-path: ") + std::string(keyword));
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value, testing::VariantWith<GeometryBoxClipPath>(
                                                              GeometryBoxClipPath{expectedBox}))));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("clip-path: fill-box");
    const css::Declaration dup =
        css::CSS::ParseStyleAttribute("clip-path: fill-box stroke-box").at(0);
    EXPECT_TRUE(registry.parseProperty(dup, Specificity::Override()).has_value());
    EXPECT_THAT(registry.clipPath.get(),
                Optional(testing::Field(&ClipPath::value,
                                        testing::VariantWith<GeometryBoxClipPath>(
                                            GeometryBoxClipPath{RadialClipPath::Box::Fill}))));
  }
}

TEST(PropertyRegistry, TextDecorationLineOfErrors) {
  for (const std::string_view line : {"spelling-error", "grammar-error"}) {
    for (const std::string_view property : {"text-decoration-line", "text-decoration"}) {
      const std::string name(property);
      SCOPED_TRACE(name + ": " + std::string(line));
      PropertyRegistry registry;
      registry.parseStyle(name + ": " + std::string(line));
      EXPECT_THAT(registry.textDecoration.get(), Optional(ToStringIs(std::string(line))));

      // It cannot be combined with another line.
      for (const std::string_view other :
           {"none", "underline", "blink", "spelling-error", "grammar-error"}) {
        for (const std::string& value : {std::string(line) + " " + std::string(other),
                                         std::string(other) + " " + std::string(line)}) {
          const css::Declaration declaration =
              css::CSS::ParseStyleAttribute(name + ": " + value).at(0);
          EXPECT_THAT(PropertyRegistry().parseProperty(declaration, Specificity()),
                      ParseErrorIs("Invalid text-decoration value"))
              << value;
        }
      }
    }
  }
}

TEST(PropertyRegistry, BlinkAndLineRelativeBaselineShift) {
  {
    PropertyRegistry registry;
    registry.parseStyle("text-decoration: underline blink");
    EXPECT_TRUE(registry.textDecoration.isSpecified());
    EXPECT_THAT(registry.textDecoration.get(),
                Optional(TextDecoration::Underline | TextDecoration::Blink));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("text-decoration-line: blink");
    EXPECT_TRUE(registry.textDecoration.isSpecified());
    EXPECT_THAT(registry.textDecoration.get(), Optional(TextDecoration::Blink));
  }

  for (const std::string_view invalid :
       {"text-decoration: none blink", "text-decoration: blink blink",
        "text-decoration-line: blink none"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle(invalid);
    EXPECT_FALSE(registry.textDecoration.isSpecified());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: top");
    EXPECT_TRUE(registry.baselineShift.isSpecified());
    EXPECT_THAT(registry.baselineShift.get(), Optional(BaselineShift::Top()));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: center");
    EXPECT_TRUE(registry.baselineShift.isSpecified());
    EXPECT_THAT(registry.baselineShift.get(), Optional(BaselineShift::Center()));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: bottom");
    EXPECT_TRUE(registry.baselineShift.isSpecified());
    EXPECT_THAT(registry.baselineShift.get(), Optional(BaselineShift::Bottom()));
  }

  // Authored -0.33em / 0.4em lengths stay Length rather than colliding with sub / super keywords.
  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: -0.33em");
    EXPECT_THAT(
        registry.baselineShift.get(),
        Optional(BaselineShift(BaselineShiftKeyword::Length, Lengthd(-0.33, Lengthd::Unit::Em))));
  }
  {
    PropertyRegistry registry;
    registry.parseStyle("baseline-shift: 0.4em");
    EXPECT_THAT(
        registry.baselineShift.get(),
        Optional(BaselineShift(BaselineShiftKeyword::Length, Lengthd(0.4, Lengthd::Unit::Em))));
  }
}

TEST(PropertyRegistry, SidewaysWritingModes) {
  {
    PropertyRegistry registry;
    registry.parseStyle("writing-mode: sideways-rl");
    EXPECT_TRUE(registry.writingMode.isSpecified());
    EXPECT_THAT(registry.writingMode.get(), Optional(WritingMode::SidewaysRl));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("writing-mode: sideways-lr");
    EXPECT_TRUE(registry.writingMode.isSpecified());
    EXPECT_THAT(registry.writingMode.get(), Optional(WritingMode::SidewaysLr));
  }
}

TEST(PropertyRegistry, FilterRejectsCommasAndTrailingTokensAfterNone) {
  for (const std::string_view invalid : {
           "blur(1px), blur(2px)",
           ",,blur(1px)",
           "blur(1px),",
           "url(#a), url(#b)",
           "none blur(1px)",
           "none, blur(1px)",
           "none none",
           "blur(1px) none",
       }) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("filter: invert(1)");
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: " + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid filter value")));
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::ElementsAre(FilterInvertIs(1.0)));

    PropertyRegistry presentation;
    EXPECT_THAT(presentation.parsePresentationAttribute("filter", invalid),
                ParseErrorIs("Invalid filter value"));
    EXPECT_FALSE(presentation.filter.isSpecified());
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: blur(1px)blur(2px)");
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(),
                testing::ElementsAre(FilterBlurIs(1.0, Lengthd::Unit::Px),
                                     FilterBlurIs(2.0, Lengthd::Unit::Px)));
  }

  {
    PropertyRegistry registry;
    registry.parseStyle("filter: none /* */ ");
    ASSERT_TRUE(registry.filter.isSpecified());
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::IsEmpty());
  }

  {
    PropertyRegistry presentation;
    EXPECT_THAT(presentation.parsePresentationAttribute("filter", "blur(1)blur(2)"),
                ParseResultIs(true));
    ASSERT_TRUE(presentation.filter.isSpecified());
    EXPECT_THAT(*presentation.filter.getStoredValue(),
                testing::ElementsAre(FilterBlurIs(1.0, Lengthd::Unit::None),
                                     FilterBlurIs(2.0, Lengthd::Unit::None)));
  }
}

TEST(PropertyRegistry, StrokeDasharrayAcceptsCommentsBetweenSpaces) {
  for (const std::string_view valid : {
           "5 /* */ /* */ 10",
           "5 /* */ , 10",
           "5, /* */ 10",
           "5 /* */ , /* */ 10",
       }) {
    SCOPED_TRACE(valid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("stroke-dasharray: " + std::string(valid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                testing::Eq(std::nullopt));
    ASSERT_TRUE(registry.strokeDasharray.isSpecified());
    EXPECT_THAT(*registry.strokeDasharray.getStoredValue(),
                StrokeDasharrayIs(std::vector<Lengthd>{Lengthd(5, Lengthd::Unit::None),
                                                       Lengthd(10, Lengthd::Unit::None)}));
  }

  for (const std::string_view invalid : {"5,,10", "5 /* */ , /* */ , 10"}) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("stroke-dasharray: " + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Unexpected token in dasharray")));
    EXPECT_FALSE(registry.strokeDasharray.isSpecified());
  }
}

TEST(PropertyRegistry, FilterRejectsQuotedUrlWithExtraTokens) {
  for (const std::string_view invalid : {
           "url(\"#a\" extra)",
           "url('#a' extra)",
           "url(\"#a\" \"#b\")",
           "url(\"#a\", \"#b\")",
           "blur(1px) url(\"#a\" extra)",
           "url(\"#a\" extra) blur(1px)",
           // CSS Syntax 3, section 4.3.4: without a quote after `url(` and its spaces, this is an
           // unquoted URL, in which a comment is text and a quote is an error.
           "url( /* */ \"#a\" )",
       }) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("filter: invert(1)");
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: " + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Invalid filter value")))
        << "input=" << invalid;
    ASSERT_TRUE(registry.filter.isSpecified()) << "input=" << invalid;
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::ElementsAre(FilterInvertIs(1.0)))
        << "input=" << invalid;

    PropertyRegistry presentation;
    EXPECT_THAT(presentation.parsePresentationAttribute("filter", invalid),
                ParseErrorIs("Invalid filter value"))
        << "attribute input=" << invalid;
    EXPECT_FALSE(presentation.filter.isSpecified()) << "attribute input=" << invalid;
  }

  for (const std::string_view valid : {"url( \"#a\" )", "url( \"#a\" /* */ )"}) {
    SCOPED_TRACE(valid);
    PropertyRegistry registry;
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("filter: " + std::string(valid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                testing::Eq(std::nullopt))
        << "input=" << valid;
    ASSERT_TRUE(registry.filter.isSpecified()) << "input=" << valid;
    EXPECT_THAT(*registry.filter.getStoredValue(), testing::ElementsAre(FilterReferenceIs("#a")))
        << "input=" << valid;
  }
}

TEST(PropertyRegistry, StrokeDasharrayRejectsTrailingCommaInCssAndAttribute) {
  // SVG 2, section 13.5.7 (stroke-dasharray): "<dasharray> = [ [ <length-percentage> | <number> ]+
  // ]#". SVG 2, section 6.6 (Presentation attributes): "These are attributes whose name matches (or
  // is similar to) a given CSS property and whose value is parsed as a value of that property." CSS
  // Values and Units Level 4, section 2.2 (#mult-comma): "A hash mark (#) indicates that the
  // preceding type, word, or group occurs one or more times, separated by comma tokens (which may
  // optionally be surrounded by white space and/or comments)."
  // Both CSS declarations and presentation attributes therefore reject a trailing comma.
  for (const std::string_view invalid : {
           "5,",
           "5, ",
           "5 ,",
           "5, 10,",
           "5 10,",
           "5, 10 /* */ , /* */",
       }) {
    SCOPED_TRACE(invalid);
    PropertyRegistry registry;
    registry.parseStyle("stroke-dasharray: 2 4");
    const css::Declaration declaration =
        css::CSS::ParseStyleAttribute("stroke-dasharray: " + std::string(invalid)).at(0);
    EXPECT_THAT(registry.parseProperty(declaration, css::Specificity::StyleAttribute()),
                Optional(ParseErrorIs("Unexpected token in dasharray")))
        << "css input=" << invalid;
    ASSERT_TRUE(registry.strokeDasharray.isSpecified()) << "css input=" << invalid;
    EXPECT_THAT(*registry.strokeDasharray.getStoredValue(),
                StrokeDasharrayIs(std::vector<Lengthd>{Lengthd(2, Lengthd::Unit::None),
                                                       Lengthd(4, Lengthd::Unit::None)}))
        << "css input=" << invalid;

    PropertyRegistry presentation;
    EXPECT_THAT(presentation.parsePresentationAttribute("stroke-dasharray", invalid),
                ParseErrorIs("Unexpected token in dasharray"))
        << "attribute input=" << invalid;
    EXPECT_FALSE(presentation.strokeDasharray.isSpecified()) << "attribute input=" << invalid;
  }
}

}  // namespace donner::svg
