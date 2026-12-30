#pragma once
/// @file

#include "donner/script/ClassBuilder.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Create the class of each kind of element, for example `SVGPathElement`, and the classes that they
 * share, for example `SVGGeometryElement`. The objects of elements then use these classes.
 *
 * @param builder Creates the classes.
 * @param svgElement Prototype of `SVGElement`, the class of elements that Donner does not know.
 */
void AddElementClasses(ClassBuilder& builder, JSValueConst svgElement);

}  // namespace donner::script
