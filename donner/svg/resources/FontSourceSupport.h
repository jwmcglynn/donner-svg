#pragma once
/// @file

#include "donner/css/FontFace.h"

namespace donner::svg {

/**
 * Returns true if the linked libraries support the `format()` and `tech()` hints of \p source, an
 * entry of the `src` descriptor of an `@font-face` rule. An entry without hints is supported.
 *
 * The stylesheets of a document are parsed with this function as the `supportsFontSource` option of
 * \ref css::parser::StylesheetParserOptions. Font loading asks it again, for font faces that do not
 * come from a stylesheet. The answer depends only on \p source and on how the libraries were built,
 * so it is the same for every document in a process, and a parsed stylesheet can be shared or
 * cached.
 *
 * @param source Entry to check.
 */
bool IsFontSourceSupported(const css::FontFaceSource& source);

}  // namespace donner::svg
