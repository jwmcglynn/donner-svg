#pragma once
/// @file

#include "donner/base/Transform.h"
#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Add `DOMPoint`, `SVGPoint`, `DOMMatrix`, `SVGMatrix`, `DOMRect`, and `SVGRect` to the script
 * environment.
 *
 * `SVGPoint`, `SVGMatrix`, and `SVGRect` alias the exact same constructors as `DOMPoint`,
 * `DOMMatrix`, and `DOMRect`.
 *
 * @param builder Class builder for the script context.
 */
void AddGeometryFunctions(ClassBuilder& builder);

/// Implement `SVGGraphicsElement.prototype.getBBox()`.
JSValue GetBBox(DomCall& call);

/// Implement `SVGGraphicsElement.prototype.getCTM()`.
JSValue GetCtm(DomCall& call);

/// Implement `SVGGraphicsElement.prototype.getScreenCTM()`.
JSValue GetScreenCtm(DomCall& call);

/// Implement `SVGGeometryElement.prototype.getTotalLength()`.
JSValue GetTotalLength(DomCall& call);

/// Implement `SVGGeometryElement.prototype.getPointAtLength()`.
JSValue GetPointAtLength(DomCall& call);

/// Implement `SVGGeometryElement.prototype.isPointInFill()`.
JSValue IsPointInFill(DomCall& call);

/// Implement `SVGGeometryElement.prototype.isPointInStroke()`.
JSValue IsPointInStroke(DomCall& call);

/// Implement `SVGSVGElement.prototype.createSVGPoint()`.
JSValue CreateSvgPoint(DomCall& call);

/// Implement `SVGSVGElement.prototype.createSVGRect()`.
JSValue CreateSvgRect(DomCall& call);

/// Implement `SVGSVGElement.prototype.getIntersectionList()`.
JSValue GetIntersectionList(DomCall& call);

/// Implement `SVGSVGElement.prototype.getEnclosureList()`.
JSValue GetEnclosureList(DomCall& call);

/// Implement `SVGSVGElement.prototype.checkIntersection()`.
JSValue CheckIntersection(DomCall& call);

/// Implement `SVGSVGElement.prototype.checkEnclosure()`.
JSValue CheckEnclosure(DomCall& call);

/// Implement `SVGPathElement.prototype.getPathData()`.
JSValue GetPathData(DomCall& call);

/// Implement `SVGPathElement.prototype.setPathData()`.
JSValue SetPathData(DomCall& call);

/**
 * Create a JavaScript `DOMPoint` instance with writable `x`, `y`, `z`, and `w` properties.
 *
 * @param context Script context.
 * @param x X coordinate.
 * @param y Y coordinate.
 * @param z Z coordinate.
 * @param w Homogeneous W coordinate.
 * @return The new object, owned by the caller, or an exception.
 */
JSValue MakeDomPoint(JSContext* context, double x, double y, double z = 0.0, double w = 1.0);

/**
 * Create a JavaScript `DOMMatrix` instance with writable `a`..`f` properties.
 *
 * @param context Script context.
 * @param matrix Affine 2D transform.
 * @return The new object, owned by the caller, or an exception.
 */
JSValue MakeDomMatrix(JSContext* context, const Transform2d& matrix);

/**
 * Read a `DOMPointInit` dictionary (`x`, `y`, `z`, `w`, defaulting to `0, 0, 0, 1`).
 *
 * @param context Script context.
 * @param value Value to read. Must be an object (unless `undefined`/`null`).
 * @param[out] x X coordinate.
 * @param[out] y Y coordinate.
 * @param[out] z Z coordinate.
 * @param[out] w Homogeneous W coordinate.
 * @return False after throwing an exception on invalid input.
 */
bool ReadPointInit(JSContext* context, JSValueConst value, double& x, double& y, double& z,
                   double& w);

/**
 * Create a JavaScript `DOMRect` instance with writable `x`, `y`, `width`, and `height` properties.
 *
 * @param context Script context.
 * @param x X coordinate.
 * @param y Y coordinate.
 * @param width Rectangle width.
 * @param height Rectangle height.
 * @return The new object, owned by the caller, or an exception.
 */
JSValue MakeDomRect(JSContext* context, double x, double y, double width, double height);

/**
 * Read a `DOMRectInit` dictionary (`x`, `y`, `width`, `height`, defaulting to `0`).
 *
 * @param context Script context.
 * @param value Value to read. Must be an object (unless `undefined`/`null`).
 * @param[out] x X coordinate.
 * @param[out] y Y coordinate.
 * @param[out] width Rectangle width.
 * @param[out] height Rectangle height.
 * @return False after throwing an exception on invalid input.
 */
bool ReadRectInit(JSContext* context, JSValueConst value, double& x, double& y, double& width,
                  double& height);

}  // namespace donner::script
