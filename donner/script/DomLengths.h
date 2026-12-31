#pragma once
/// @file

#include <cstddef>
#include <cstdint>

#include "donner/script/ClassBuilder.h"
#include "donner/script/DomAnimatedValues.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "quickjs.h"

namespace donner::script {

/// Attributes that scripts see as an `SVGAnimatedLength`. An attribute has several values here if
/// its initial value depends on the element.
enum class LengthAttribute : std::uint8_t {
  X,
  Y,
  Width,
  Height,
  Cx,
  Cy,
  R,
  Rx,
  Ry,
  X1,
  Y1,
  X2,
  Y2,
  RefX,
  RefY,
  MarkerWidth,
  MarkerHeight,
  StartOffset,
  TextLength,
  RootWidth,  ///< `width` of `<svg>`.
  RootHeight,
  RegionX,  ///< `x` of `<filter>` and `<mask>`.
  RegionY,
  RegionWidth,
  RegionHeight,
  PrimitiveX,  ///< `x` of a filter primitive.
  PrimitiveY,
  PrimitiveWidth,
  PrimitiveHeight,
  LinearX1,  ///< `x1` of `<linearGradient>`.
  LinearY1,
  LinearX2,
  LinearY2,
  RadialCx,  ///< `cx` of `<radialGradient>`.
  RadialCy,
  RadialR,
  RadialFx,
  RadialFy,
  RadialFr,
};

/// Getter of a property such as `rect.width`, which is an `SVGAnimatedLength`.
template <LengthAttribute kAttribute>
JSValue GetAnimatedLength(DomCall& call) {
  return GetAttributeObject(call, ElementView::AnimatedLength,
                            static_cast<std::size_t>(kAttribute));
}

/// Create the classes `SVGAnimatedLength` and `SVGLength`.
void AddLengthClasses(ClassBuilder& builder);

}  // namespace donner::script
