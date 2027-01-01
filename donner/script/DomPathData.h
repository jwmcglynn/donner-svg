#pragma once
/// @file

#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/// Implement `SVGPathElement.prototype.getPathData()`.
JSValue GetPathData(DomCall& call);

/// Implement `SVGPathElement.prototype.setPathData()`.
JSValue SetPathData(DomCall& call);

}  // namespace donner::script
