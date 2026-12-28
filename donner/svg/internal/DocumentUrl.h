#pragma once
/// @file
/// Internal bridge letting the editor change the URL of an open document, for example after
/// "Save As", without a new parse.

#include <string_view>

#include "donner/svg/SVGDocument.h"

namespace donner::svg::internal {

/**
 * Change the URL that \ref SVGDocument::Settings::documentUrl set, and invalidate everything that
 * was resolved with the old one. The source text does not change.
 *
 * Style sheets and SVG files that the document already loaded keep the URLs from their load.
 *
 * @param document Document to change.
 * @param documentUrl New URL, or empty for a document without one.
 * @return True if the URL changed.
 */
bool SetDocumentUrl(SVGDocument& document, std::string_view documentUrl);

}  // namespace donner::svg::internal
