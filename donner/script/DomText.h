#pragma once
/// @file

#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/// Implement `SVGTextContentElement.prototype.getNumberOfChars()`.
JSValue GetNumberOfChars(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getComputedTextLength()`.
JSValue GetComputedTextLength(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getSubStringLength()`.
JSValue GetSubStringLength(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getStartPositionOfChar()`.
JSValue GetStartPositionOfChar(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getEndPositionOfChar()`.
JSValue GetEndPositionOfChar(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getExtentOfChar()`.
JSValue GetExtentOfChar(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getRotationOfChar()`.
JSValue GetRotationOfChar(DomCall& call);

/// Implement `SVGTextContentElement.prototype.getCharNumAtPosition()`.
JSValue GetCharNumAtPosition(DomCall& call);

}  // namespace donner::script
